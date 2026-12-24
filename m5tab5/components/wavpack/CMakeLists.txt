# WavPack's decoder: BSD-3-Clause, from https://github.com/dbry/WavPack
#
# 10011. The files below, unmodified, fetched by cmake/vendored.cmake (or
# tools/fetch_vendored.sh) at a pinned commit and checked against a SHA256;
# gitignored, not committed. Of the library, what decodes: no encoder, no
# tags (covertag.c reads those), no WavPack 1 to 3, no DSD, no threads.
idf_component_register(
    SRCS "common_utils.c" "decorr_utils.c" "entropy_utils.c" "open_utils.c"
         "read_words.c" "unpack.c" "unpack_floats.c" "unpack_seek.c"
         "unpack_utils.c"
    INCLUDE_DIRS "."
)
# Upstream's warnings stay upstream's; and it is a decoder, so -O3, as
# decoder.c is.
target_compile_options(${COMPONENT_LIB} PRIVATE -w -O3)
target_compile_definitions(${COMPONENT_LIB} PRIVATE NO_TAGS)
