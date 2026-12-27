// SPDX-License-Identifier: Apache-2.0
// From an XRGB8888 picture to what an Android stream wants: cut and scale, then full-range BT.601 NV12/NV21, RGBA or JPEG.
#pragma once

#include "w737_camera_image.h"

#include <libyuv/convert_from_argb.h>
#include <libyuv/planar_functions.h>
#include <libyuv/scale_argb.h>

#include <cstddef>
#include <cstdio>  // jpeglib.h uses FILE and size_t without including them

#include <jpeglib.h>

#include <csetjmp>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace w737::camera {

struct ArgbView {
    const uint8_t* data{nullptr};
    int stride{0};
    int w{0};
    int h{0};
};

class Converter {
public:
    // The cut and scaled picture. It is the source itself if there is nothing to scale, otherwise it lives until the
    // next call.
    bool scale(const ArgbView& src, const Rect& crop, int w, int h, bool best, ArgbView* out) {
        const uint8_t* from = src.data + static_cast<ptrdiff_t>(crop.y) * src.stride + static_cast<ptrdiff_t>(crop.x) * 4;
        if (crop.w == w && crop.h == h) {
            *out = {from, src.stride, w, h};
            return true;
        }
        scaled_.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        if (libyuv::ARGBScale(from, src.stride, crop.w, crop.h, scaled_.data(), w * 4, w, h,
                              best ? libyuv::kFilterBox : libyuv::kFilterBilinear) != 0) {
            return false;
        }
        *out = {scaled_.data(), w * 4, w, h};
        return true;
    }

    bool to_nv12(const ArgbView& in, uint8_t* y, int y_stride, uint8_t* uv, int uv_stride, bool vu) {
        const int cw = (in.w + 1) / 2, ch = (in.h + 1) / 2;
        const size_t plane = static_cast<size_t>(cw) * static_cast<size_t>(ch);
        chroma_.resize(plane * 2);
        uint8_t* const u = chroma_.data();
        uint8_t* const v = u + plane;
        if (libyuv::ARGBToJ420(in.data, in.stride, y, y_stride, u, cw, v, cw, in.w, in.h) != 0) return false;
        libyuv::MergeUVPlane(vu ? v : u, cw, vu ? u : v, cw, uv, uv_stride, cw, ch);
        return true;
    }

    bool to_rgba(const ArgbView& in, uint8_t* rgba, int stride) {
        return libyuv::ARGBToABGR(in.data, in.stride, rgba, stride, in.w, in.h) == 0;
    }

    // The JPEG file with the orientation as EXIF, empty on failure.
    static std::vector<uint8_t> to_jpeg(const ArgbView& in, int quality, int orientation) {
        struct Error {
            jpeg_error_mgr base;
            jmp_buf jump;
        };
        Error error{};
        jpeg_compress_struct c{};
        unsigned char* file = nullptr;
        unsigned long size = 0;  // NOLINT: the type of the libjpeg interface
        const std::vector<uint8_t> exif = exif_orientation(orientation);
        std::vector<uint8_t> out;
        c.err = jpeg_std_error(&error.base);
        error.base.error_exit = [](j_common_ptr info) { longjmp(reinterpret_cast<Error*>(info->err)->jump, 1); };
        if (setjmp(error.jump) != 0) {
            jpeg_destroy_compress(&c);
            std::free(file);
            return {};
        }
        jpeg_create_compress(&c);
        jpeg_mem_dest(&c, &file, &size);
        c.image_width = static_cast<JDIMENSION>(in.w);
        c.image_height = static_cast<JDIMENSION>(in.h);
        c.input_components = 4;
        c.in_color_space = JCS_EXT_BGRX;
        jpeg_set_defaults(&c);
        jpeg_set_quality(&c, quality, TRUE);
        c.write_JFIF_header = FALSE;  // an EXIF block has to be the first one
        jpeg_start_compress(&c, TRUE);
        jpeg_write_marker(&c, JPEG_APP0 + 1, exif.data(), static_cast<unsigned int>(exif.size()));
        while (c.next_scanline < c.image_height) {
            JSAMPROW row = const_cast<uint8_t*>(in.data) + static_cast<ptrdiff_t>(c.next_scanline) * in.stride;
            jpeg_write_scanlines(&c, &row, 1);
        }
        jpeg_finish_compress(&c);
        jpeg_destroy_compress(&c);
        out.assign(file, file + size);
        std::free(file);
        return out;
    }

private:
    std::vector<uint8_t> scaled_;
    std::vector<uint8_t> chroma_;
};

}  // namespace w737::camera
