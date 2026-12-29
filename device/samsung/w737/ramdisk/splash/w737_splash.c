// SPDX-License-Identifier: Apache-2.0
// w737_splash.c - picture between the start of the display driver and Android's own boot animation.
//
// Draws into /dev/fb0 of msm (never a DRM master) and needs no file any more once it runs: the framebuffer, the
// console and /proc are opened before switch_root. It ends as soon as the composer or the boot animation of Android
// runs, and after 60 s in any case. Every fault ends the program only; the boot goes on without a picture.
//
//   w737-splash                              on the tablet, started by /init with w737.splash=1
//   w737-splash --frames <dir> <n> <w> <h>   the same picture as PPM files, 30 per second, for the preview
//   w737-splash --self-test
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FPS 30
#define LIFE_S 60
#define WAIT_FB_S 10

struct target {
	uint8_t *mem;
	size_t size;
	int w, h, stride, bytes;
	struct fb_bitfield r, g, b;
};

struct box {
	int x, y, w, h;
	uint32_t *px; // 0x00RRGGBB
};

struct scene {
	struct box logo, bar;
	uint8_t *mask;
	float *shine;
	int shine_n;
};

static volatile sig_atomic_t stop;

static void on_term(int sig)
{
	(void)sig;
	stop = 1;
}

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static float smooth(float v)
{
	v = clampf(v, 0.0f, 1.0f);
	return v * v * (3.0f - 2.0f * v);
}

static double now_s(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* ---- output ---- */

static uint32_t channel(uint32_t v8, const struct fb_bitfield *f)
{
	return f->length >= 8 ? v8 << f->offset : (v8 >> (8 - f->length)) << f->offset;
}

static int target_ok(const struct target *t)
{
	const struct fb_bitfield *f[3] = {&t->r, &t->g, &t->b};

	if (t->bytes < 2 || t->bytes > 4 || t->w < 320 || t->h < 200 || t->w > 8192 || t->h > 8192)
		return 0;
	if (t->stride < t->w * t->bytes || (size_t)t->stride * (size_t)t->h > t->size)
		return 0;
	for (int i = 0; i < 3; i++)
		if (f[i]->length < 1 || f[i]->length > 8 || f[i]->msb_right ||
		    f[i]->offset + f[i]->length > (uint32_t)t->bytes * 8)
			return 0;
	return 1;
}

static void put_box(const struct target *t, const struct box *b)
{
	uint8_t line[8192 * 4];

	for (int y = 0; y < b->h; y++) {
		const uint32_t *src = b->px + (size_t)y * (size_t)b->w;
		uint8_t *out = line;

		for (int x = 0; x < b->w; x++) {
			uint32_t c = src[x];
			uint32_t v = channel(c >> 16 & 255, &t->r) | channel(c >> 8 & 255, &t->g) |
				     channel(c & 255, &t->b);

			for (int i = 0; i < t->bytes; i++)
				*out++ = (uint8_t)(v >> (8 * i));
		}
		memcpy(t->mem + (size_t)(b->y + y) * (size_t)t->stride + (size_t)b->x * (size_t)t->bytes, line,
		       (size_t)b->w * (size_t)t->bytes);
	}
}

/* ---- picture ---- */

struct point {
	float x, y;
};

static float to_segment(struct point p, struct point a, struct point b)
{
	float dx = b.x - a.x, dy = b.y - a.y;
	float k = clampf(((p.x - a.x) * dx + (p.y - a.y) * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);
	float ex = p.x - a.x - k * dx, ey = p.y - a.y - k * dy;

	return sqrtf(ex * ex + ey * ey);
}

// A stroke of <n> points, height of the letters = 1, y grows downwards
static void stroke(struct scene *s, const struct point *pt, int n, float left)
{
	const float half = 0.075f, scale = (float)s->logo.h;

	for (int i = 0; i + 1 < n; i++) {
		struct point a = {pt[i].x + left, pt[i].y}, b = {pt[i + 1].x + left, pt[i + 1].y};
		int x0 = (int)((fminf(a.x, b.x) - half) * scale) - 2, x1 = (int)((fmaxf(a.x, b.x) + half) * scale) + 2;
		int y0 = (int)((fminf(a.y, b.y) - half) * scale) - 2, y1 = (int)((fmaxf(a.y, b.y) + half) * scale) + 2;

		for (int y = y0 < 0 ? 0 : y0; y <= y1 && y < s->logo.h; y++)
			for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < s->logo.w; x++) {
				struct point p = {((float)x + 0.5f) / scale, ((float)y + 0.5f) / scale};
				float c = clampf(0.5f + (half - to_segment(p, a, b)) * scale, 0.0f, 1.0f) * 255.0f;
				uint8_t *m = s->mask + (size_t)y * (size_t)s->logo.w + (size_t)x;

				if (c > (float)*m)
					*m = (uint8_t)c;
			}
	}
}

static int scene_init(struct scene *s, int w, int h)
{
	static const struct point W[] = {{0.08f, 0.08f}, {0.33f, 0.92f}, {0.58f, 0.32f}, {0.83f, 0.92f}, {1.08f, 0.08f}};
	static const struct point seven[] = {{0.08f, 0.08f}, {0.60f, 0.08f}, {0.26f, 0.92f}};
	struct point three[34];
	const float pi = 3.14159265f, width = 1.16f + 3 * 0.68f + 3 * 0.12f;
	int n = 0;

	memset(s, 0, sizeof(*s));
	for (int i = 0; i <= 16; i++) {
		float a = (-160.0f + 250.0f * (float)i / 16.0f) * pi / 180.0f;
		three[n++] = (struct point){0.32f + 0.215f * cosf(a), 0.295f + 0.215f * sinf(a)};
	}
	for (int i = 0; i <= 16; i++) {
		float a = (-90.0f + 250.0f * (float)i / 16.0f) * pi / 180.0f;
		three[n++] = (struct point){0.32f + 0.205f * 1.05f * cosf(a), 0.715f + 0.205f * sinf(a)};
	}

	s->logo.h = h / 6;
	s->logo.w = (int)(width * (float)s->logo.h);
	if (s->logo.w > w * 9 / 10) {
		s->logo.h = (int)((float)(w * 9 / 10) / width);
		s->logo.w = w * 9 / 10;
	}
	s->logo.x = (w - s->logo.w) / 2;
	s->logo.y = h * 9 / 20 - s->logo.h / 2;
	s->bar.w = w * 28 / 100;
	s->bar.h = h / 200 > 3 ? h / 200 : 3;
	s->bar.x = (w - s->bar.w) / 2;
	s->bar.y = s->logo.y + s->logo.h + h / 11;
	s->shine_n = s->logo.w + s->logo.h;
	s->mask = calloc((size_t)s->logo.w * (size_t)s->logo.h, 1);
	s->shine = calloc((size_t)s->shine_n, sizeof(float));
	s->logo.px = calloc((size_t)s->logo.w * (size_t)s->logo.h, 4);
	s->bar.px = calloc((size_t)s->bar.w * (size_t)s->bar.h, 4);
	if (!s->mask || !s->shine || !s->logo.px || !s->bar.px)
		return 0;
	stroke(s, W, 5, 0.0f);
	stroke(s, seven, 3, 1.28f);
	stroke(s, three, n, 2.08f);
	stroke(s, seven, 3, 2.88f);
	return 1;
}

static void scene_free(struct scene *s)
{
	free(s->mask);
	free(s->shine);
	free(s->logo.px);
	free(s->bar.px);
}

static uint32_t rgb(float r, float g, float b)
{
	return (uint32_t)clampf(r, 0.0f, 255.0f) << 16 | (uint32_t)clampf(g, 0.0f, 255.0f) << 8 |
	       (uint32_t)clampf(b, 0.0f, 255.0f);
}

static void scene_draw(struct scene *s, float t)
{
	const float fade = smooth(t / 0.9f), n = (float)s->shine_n;
	const float centre = fmodf(t, 2.4f) / 1.5f * 1.4f - 0.2f;

	for (int i = 0; i < s->shine_n; i++) {
		float d = ((float)i / n - centre) / 0.06f;

		s->shine[i] = d * d < 20.0f ? expf(-d * d) : 0.0f;
	}
	for (int y = 0; y < s->logo.h; y++)
		for (int x = 0; x < s->logo.w; x++) {
			size_t at = (size_t)y * (size_t)s->logo.w + (size_t)x;
			float k = (float)s->mask[at] / 255.0f * fade, z;

			if (s->mask[at] == 0)
				continue; // black from the start
			z = s->shine[x + (s->logo.h - 1 - y) / 2];
			s->logo.px[at] = rgb(k * (96.0f + 159.0f * z), k * (150.0f + 105.0f * z), k * (205.0f + 50.0f * z));
		}

	// A light that runs from left to right in a dim rail
	const float len = 0.30f, head = smooth(fmodf(t, 1.6f) / 1.6f) * (1.0f + len);

	for (int x = 0; x < s->bar.w; x++) {
		float u = ((float)x + 0.5f) / (float)s->bar.w, tail = (u - (head - len)) / len;
		float on = u <= head && tail > 0.0f ? smooth(tail) : 0.0f;
		uint32_t c = rgb(fade * (22.0f + 100.0f * on), fade * (27.0f + 170.0f * on), fade * (34.0f + 221.0f * on));

		for (int y = 0; y < s->bar.h; y++)
			s->bar.px[(size_t)y * (size_t)s->bar.w + (size_t)x] = c;
	}
}

/* ---- tablet ---- */

// Has Android started to draw? Looks at the command lines below an open /proc.
static int android_draws(DIR *proc)
{
	const struct dirent *e;

	rewinddir(proc);
	while ((e = readdir(proc)) != NULL) {
		char path[64], cmd[160];
		ssize_t n;
		int fd;

		if (e->d_name[0] < '1' || e->d_name[0] > '9' || strlen(e->d_name) > 10)
			continue;
		snprintf(path, sizeof(path), "%.10s/cmdline", e->d_name);
		fd = openat(dirfd(proc), path, O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			continue;
		n = read(fd, cmd, sizeof(cmd) - 1);
		close(fd);
		if (n <= 0)
			continue;
		cmd[n] = 0; // the first word is enough
		if (strstr(cmd, "composer.hwc3") || strstr(cmd, "/bootanimation"))
			return 1;
	}
	return 0;
}

static int open_fb(struct target *t)
{
	const double end = now_s() + WAIT_FB_S;

	while (!stop && now_s() < end) {
		struct fb_fix_screeninfo fix;
		struct fb_var_screeninfo var;
		int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);

		// Before msm, fb0 belongs to the firmware's framebuffer, which goes away
		if (fd >= 0 && ioctl(fd, FBIOGET_FSCREENINFO, &fix) == 0 && strncmp(fix.id, "msm", 3) == 0 &&
		    ioctl(fd, FBIOGET_VSCREENINFO, &var) == 0) {
			*t = (struct target){.size = fix.smem_len, .w = (int)var.xres, .h = (int)var.yres,
					     .stride = (int)fix.line_length, .bytes = (int)var.bits_per_pixel / 8,
					     .r = var.red, .g = var.green, .b = var.blue};
			if (var.xoffset || var.yoffset || !target_ok(t)) {
				close(fd);
				return -1;
			}
			t->mem = mmap(NULL, t->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			if (t->mem == MAP_FAILED) {
				close(fd);
				return -1;
			}
			return fd;
		}
		if (fd >= 0)
			close(fd);
		usleep(40000);
	}
	return -1;
}

static int run(void)
{
	const double begin = now_s();
	struct target t;
	struct scene s;
	DIR *proc = opendir("/proc");
	int tty = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);
	int fb, done = 0;

	signal(SIGTERM, on_term);
	signal(SIGHUP, SIG_IGN);
	signal(SIGPIPE, SIG_IGN);
	alarm(LIFE_S + WAIT_FB_S + 5); // whatever happens
	setpriority(PRIO_PROCESS, 0, 5);
	if (proc == NULL)
		return 0;
	fb = open_fb(&t);
	if (fb < 0 || !scene_init(&s, t.w, t.h))
		return 0;
	close(0);
	close(1);
	close(2);
	if (tty >= 0)
		ioctl(tty, KDSETMODE, KD_GRAPHICS); // no text and no cursor in between
	for (int y = 0; y < t.h; y++)
		memset(t.mem + (size_t)y * (size_t)t.stride, 0, (size_t)t.w * (size_t)t.bytes);

	const double start = now_s();

	for (long n = 0; !stop && now_s() - begin < LIFE_S; n++) {
		double next = start + (double)(n + 1) / FPS, rest;

		scene_draw(&s, (float)(now_s() - start));
		put_box(&t, &s.logo);
		put_box(&t, &s.bar);
		if (n % 10 == 9 && android_draws(proc)) {
			done = 1;
			break;
		}
		rest = next - now_s();
		if (rest > 0)
			usleep((useconds_t)(rest * 1e6));
		else
			n = (long)((now_s() - start) * FPS); // late: leave pictures out
	}
	// Android comes: the last picture stays until it draws. Otherwise the text console is needed again.
	if (!done && tty >= 0)
		ioctl(tty, KDSETMODE, KD_TEXT);
	return 0;
}

/* ---- preview and test ---- */

static struct target memory_target(int w, int h, int stride, int bytes, const int *f)
{
	struct target t = {.w = w, .h = h, .stride = stride, .bytes = bytes, .size = (size_t)stride * (size_t)h,
			   .r = {(uint32_t)f[0], (uint32_t)f[1], 0}, .g = {(uint32_t)f[2], (uint32_t)f[3], 0},
			   .b = {(uint32_t)f[4], (uint32_t)f[5], 0}};

	t.mem = calloc(t.size, 1);
	return t;
}

static int frames(const char *dir, int count, int w, int h)
{
	static const int rgb24[6] = {0, 8, 8, 8, 16, 8}; // red first in memory, as PPM wants it
	struct target t = memory_target(w, h, w * 3, 3, rgb24);
	struct scene s;

	if (!t.mem || !target_ok(&t) || !scene_init(&s, w, h))
		return 1;
	for (int n = 0; n < count; n++) {
		char name[512];
		FILE *f;

		scene_draw(&s, (float)n / FPS);
		put_box(&t, &s.logo);
		put_box(&t, &s.bar);
		snprintf(name, sizeof(name), "%s/%04d.ppm", dir, n);
		f = fopen(name, "wb");
		if (!f)
			return 1;
		fprintf(f, "P6\n%d %d\n255\n", w, h);
		fwrite(t.mem, 1, t.size, f);
		if (fclose(f) != 0)
			return 1;
	}
	free(t.mem);
	scene_free(&s);
	return 0;
}

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static int fake_process(const char *root, const char *pid, const char *cmd, size_t n)
{
	char p[300];
	FILE *f;

	snprintf(p, sizeof(p), "%s/%s", root, pid);
	mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/%s/cmdline", root, pid);
	f = fopen(p, "wb");
	if (!f)
		return 0;
	fwrite(cmd, 1, n, f);
	return fclose(f) == 0;
}

static int self_test(void)
{
	static const struct {
		int bytes;
		int f[6];
	} fmt[] = {{4, {16, 8, 8, 8, 0, 8}}, {4, {0, 8, 8, 8, 16, 8}}, {3, {16, 8, 8, 8, 0, 8}}, {2, {11, 5, 5, 6, 0, 5}}};
	int bad = 0;

	for (size_t i = 0; i < sizeof(fmt) / sizeof(fmt[0]); i++) {
		const int w = 2160, h = 1440, stride = w * fmt[i].bytes + 64;
		struct target t = memory_target(w, h, stride, fmt[i].bytes, fmt[i].f);
		struct scene s;
		size_t lit = 0, outside = 0, padding = 0;

		CHECK(t.mem && target_ok(&t) && scene_init(&s, w, h));
		CHECK(s.logo.x > 0 && s.logo.x + s.logo.w < w && s.bar.y + s.bar.h < h && s.logo.y > 0);
		scene_draw(&s, 0.0f);
		put_box(&t, &s.logo);
		for (size_t k = 0; k < t.size; k++)
			lit += t.mem[k] != 0;
		CHECK(lit == 0); // the first picture is black
		scene_draw(&s, 1.5f);
		put_box(&t, &s.logo);
		put_box(&t, &s.bar);
		for (int y = 0; y < h; y++)
			for (int x = 0; x < stride; x++) {
				int v = t.mem[(size_t)y * (size_t)stride + (size_t)x] != 0, px = x / fmt[i].bytes;
				int in = (y >= s.logo.y && y < s.logo.y + s.logo.h && px >= s.logo.x && px < s.logo.x + s.logo.w) ||
					 (y >= s.bar.y && y < s.bar.y + s.bar.h && px >= s.bar.x && px < s.bar.x + s.bar.w);

				lit += (size_t)v;
				outside += (size_t)(v && !in);
				padding += (size_t)(v && x >= w * fmt[i].bytes);
			}
		CHECK(lit > 100000 && outside == 0 && padding == 0);
		t.stride = 100;
		CHECK(!target_ok(&t));
		t.stride = stride;
		t.size -= 1;
		CHECK(!target_ok(&t));
		free(t.mem);
		scene_free(&s);
	}

	char root[] = "/tmp/w737-splash.XXXXXX";
	DIR *d;

	CHECK(mkdtemp(root) != NULL);
	CHECK(fake_process(root, "1", "/system/bin/init\0second_stage", 29) && fake_process(root, "7", "", 0));
	d = opendir(root);
	CHECK(d && !android_draws(d));
	CHECK(fake_process(root, "812", "/vendor/bin/hw/android.hardware.composer.hwc3-service.drm", 58));
	CHECK(d && android_draws(d));
	CHECK(fake_process(root, "812", "x", 2) && !android_draws(d));
	CHECK(fake_process(root, "99", "/system/bin/bootanimation", 26) && android_draws(d));
	if (d)
		closedir(d);
	if (bad)
		printf("w737-splash: %d checks FAILED\n", bad);
	else
		puts("w737-splash: self-test PASS");
	return bad != 0;
}

int main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "--self-test") == 0)
		return self_test();
	if (argc == 6 && strcmp(argv[1], "--frames") == 0)
		return frames(argv[2], atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
	return argc == 1 ? run() : 2;
}
