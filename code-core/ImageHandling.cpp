// Copyright (c) 2025-2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
/* This file is a thin wrapper around libpng, libjpeg etc. 
So that our application has a single consistent interface for loading images from both disk and memory. 
It also handles the normalization of different PNG formats to a common RGBA8 format, 
which simplifies rendering code later on. */

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <png.h>

struct PngMemoryReaderState { // Structure to keep track of memory reading
    const unsigned char* buffer;
    size_t size;
    size_t current_pos;
};

// Custom Callback for libpng to read from memory
void PngReadFromMemory(png_structp png_ptr, png_bytep outBytes, png_size_t byteCountToRead) {
    PngMemoryReaderState* state = (PngMemoryReaderState*)png_get_io_ptr(png_ptr);

    if (state->current_pos + byteCountToRead > state->size) {
        png_error(png_ptr, "Read Error: Unexpected end of PNG data in memory.");
    }

    memcpy(outBytes, state->buffer + state->current_pos, byteCountToRead);
    state->current_pos += byteCountToRead;
}

static void NormalizePngToRgba8(png_structp png, png_infop info) {
    const png_byte color_type = png_get_color_type(png, info);
    const png_byte bit_depth = png_get_bit_depth(png, info);

    if (bit_depth == 16) png_set_strip_16(png);
    if (color_type == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);

    if (color_type == PNG_COLOR_TYPE_RGB ||
        color_type == PNG_COLOR_TYPE_GRAY ||
        color_type == PNG_COLOR_TYPE_PALETTE)
        png_set_filler(png, 0xFF, PNG_FILLER_AFTER);

    if (color_type == PNG_COLOR_TYPE_GRAY ||
        color_type == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);

    png_read_update_info(png, info);
}

// Load PNG from raw memory bytes. Returns true on success; on failure leaves outputs null/zero.
bool LoadPngImageFromMemory(const void* data, size_t size, unsigned char** image_data, int* width, int* height) {
    if (image_data) *image_data = nullptr;
    if (width) *width = 0;
    if (height) *height = 0;

    if (!data || size == 0 || !image_data || !width || !height) return false;

    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) return false;

    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, NULL, NULL);
        return false;
    }

    unsigned char* volatile pixels = nullptr;
    png_bytep* volatile row_pointers = nullptr;

    if (setjmp(png_jmpbuf(png))) {
        free(row_pointers);
        free(pixels);
        png_destroy_read_struct(&png, &info, NULL);
        return false;
    }

    // Use custom read function instead of png_init_io
    PngMemoryReaderState state = { (const unsigned char*)data, size, 0 };
    png_set_read_fn(png, &state, PngReadFromMemory);

    png_read_info(png, info);

    const png_uint_32 imgWidth = png_get_image_width(png, info);
    const png_uint_32 imgHeight = png_get_image_height(png, info);
    if (imgWidth == 0 || imgHeight == 0 ||
        imgWidth > static_cast<png_uint_32>(INT_MAX) ||
        imgHeight > static_cast<png_uint_32>(INT_MAX)) {
        png_destroy_read_struct(&png, &info, NULL);
        return false;
    }

    NormalizePngToRgba8(png, info);

    const png_size_t rowBytes = png_get_rowbytes(png, info);
    if (rowBytes == 0 || rowBytes > SIZE_MAX / imgHeight) {
        png_destroy_read_struct(&png, &info, NULL);
        return false;
    }

    pixels = (unsigned char*)malloc(rowBytes * imgHeight);
    row_pointers = (png_bytep*)malloc(sizeof(png_bytep) * imgHeight);
    if (!pixels || !row_pointers) {
        free(row_pointers);
        free(pixels);
        png_destroy_read_struct(&png, &info, NULL);
        return false;
    }

    for (png_uint_32 y = 0; y < imgHeight; y++) {
        row_pointers[y] = pixels + y * rowBytes;
    }

    png_read_image(png, row_pointers);

    free(row_pointers);
    png_destroy_read_struct(&png, &info, NULL);

    *image_data = pixels;
    *width = static_cast<int>(imgWidth);
    *height = static_cast<int>(imgHeight);
    return true;
}

// Load PNG from disk. Returns true on success; on failure leaves outputs null/zero.
bool LoadPngImage(const char* filename, unsigned char** image_data, int* width, int* height)
{
    if (image_data) *image_data = nullptr;
    if (width) *width = 0;
    if (height) *height = 0;

    if (!filename || !image_data || !width || !height) return false;

    FILE* fp = nullptr;
    if (fopen_s(&fp, filename, "rb") != 0 || !fp) return false;

    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) {
        fclose(fp);
        return false;
    }

    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, NULL, NULL);
        fclose(fp);
        return false;
    }

    unsigned char* volatile pixels = nullptr;
    png_bytep* volatile row_pointers = nullptr;

    if (setjmp(png_jmpbuf(png))) {
        free(row_pointers);
        free(pixels);
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return false;
    }

    png_init_io(png, fp);
    png_read_info(png, info);

    const png_uint_32 imgWidth = png_get_image_width(png, info);
    const png_uint_32 imgHeight = png_get_image_height(png, info);
    if (imgWidth == 0 || imgHeight == 0 ||
        imgWidth > static_cast<png_uint_32>(INT_MAX) ||
        imgHeight > static_cast<png_uint_32>(INT_MAX)) {
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return false;
    }

    NormalizePngToRgba8(png, info);

    const png_size_t rowBytes = png_get_rowbytes(png, info);
    if (rowBytes == 0 || rowBytes > SIZE_MAX / imgHeight) {
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return false;
    }

    pixels = (unsigned char*)malloc(rowBytes * imgHeight);
    row_pointers = (png_bytep*)malloc(sizeof(png_bytep) * imgHeight);
    if (!pixels || !row_pointers) {
        free(row_pointers);
        free(pixels);
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return false;
    }

    for (png_uint_32 y = 0; y < imgHeight; y++) {
        row_pointers[y] = pixels + y * rowBytes;
    }

    png_read_image(png, row_pointers);

    fclose(fp);
    free(row_pointers);
    png_destroy_read_struct(&png, &info, NULL);

    *image_data = pixels;
    *width = static_cast<int>(imgWidth);
    *height = static_cast<int>(imgHeight);
    return true;
}
