# Codec 2.0 core headers

Unmodified copies from the Android Open Source Project, Apache License 2.0 (the notice is in every file):

- repository `platform/frameworks/av`, directory `media/codec2/core/include`
- branch `android16-qpr2-release`, commit `22fd1c5d895e45a49df5582a4b345d8e3b75e46b`

They define the binary layout and the indices of the parameters that `IConfigurable` carries, so the HAL and the
framework agree by construction. Compile them with `-isystem`. They need Clang: GCC rejects some of the flexible
array members.

`android-C2Buffer.h` is not from AOSP; see the comment in it. The functions that AOSP defines in
`media/codec2/vndk/util` are not here; `../w737_c2_params.h` has the two that the headers use.

To update: replace the files from a newer tag, change the commit above, and let the host test
(`w737_codec2_test`) check the indices.
