/**
 * rocky c++
 * Copyright 2023 Pelican Mapping
 * MIT License
 */
#pragma once

#include "Image.h"
#include "RasterPools.h"
#include "Result.h"

#include <png.h>

#include <cstddef>
#include <cstring>
#include <memory>
#include <utility>

namespace ROCKY_NAMESPACE::detail::PooledPNG
{
    struct DecodeState
    {
        const unsigned char* input;
        std::size_t inputBytes;
        unsigned char* scratch;
        std::size_t scratchBytes;
        bool scratchExhausted = false;
    };

    //! Recognize a PNG even if the bytes following its signature are malformed or absent.
    inline bool matches(const unsigned char* input, std::size_t size)
    {
        return size >= 8 && png_sig_cmp(input, 0, 8) == 0;
    }

    //! Allocate aligned libpng and zlib storage from one decode's scratch lease.
    inline png_voidp PNGCBAPI allocateScratch(png_structp png, png_alloc_size_t size)
    {
        auto& state = *static_cast<DecodeState*>(png_get_mem_ptr(png));
        void* aligned = state.scratch;
        if (!std::align(alignof(std::max_align_t), size, aligned, state.scratchBytes))
        {
            state.scratchExhausted = true;
            return nullptr;
        }
        state.scratch = static_cast<unsigned char*>(aligned) + size;
        state.scratchBytes -= size;
        return aligned;
    }

    //! Reclaim all scratch allocations together when the outer function releases the lease.
    inline void PNGCBAPI releaseScratch(png_structp, png_voidp) {}

    //! Return a libpng error to the decode frame without unwinding C++ objects.
    inline void PNGCBAPI decodeError(png_structp png, png_const_charp)
    {
        png_longjmp(png, 1);
    }

    //! Consume non-fatal libpng diagnostics on this worker.
    inline void PNGCBAPI decodeWarning(png_structp, png_const_charp) {}

    //! Deliver input bytes to libpng and signal errors on truncated reads.
    inline void PNGCBAPI readBytes(png_structp png, png_bytep destination, png_size_t count)
    {
        auto& state = *static_cast<DecodeState*>(png_get_io_ptr(png));
        if (count > state.inputBytes)
            png_error(png, "Truncated PNG");
        std::memcpy(destination, state.input, count);
        state.input += count;
        state.inputBytes -= count;
    }

    //! Decode into a caller-owned square RGBA8 slot with Rocky's bottom row first.
    inline bool readPixels(DecodeState& state, unsigned size, unsigned char* pixels)
    {
        auto* png = png_create_read_struct_2(
            PNG_LIBPNG_VER_STRING, nullptr, decodeError, decodeWarning, &state, allocateScratch, releaseScratch);
        if (!png)
            return false;

        auto* info = png_create_info_struct(png);
        if (!info)
        {
            png_destroy_read_struct(&png, nullptr, nullptr);
            return false;
        }

        // All owning C++ objects and mutable decode state live in the caller's frame.
        if (setjmp(png_jmpbuf(png)))
        {
            png_destroy_read_struct(&png, &info, nullptr);
            return false;
        }

        png_set_read_fn(png, &state, readBytes);
        png_set_user_limits(png, size, size);
        png_set_crc_action(png, PNG_CRC_ERROR_QUIT, PNG_CRC_ERROR_QUIT);
        png_set_benign_errors(png, 0);

        // Match stbi's raw sample interpretation and avoid allocating metadata buffers.
        // The negative count preserves libpng's handlers for IHDR, PLTE, tRNS, IDAT and IEND.
        png_set_keep_unknown_chunks(png, PNG_HANDLE_CHUNK_NEVER, nullptr, -1);
        png_read_info(png, info);
        if (png_get_image_width(png, info) != size || png_get_image_height(png, info) != size)
            png_error(png, "Unexpected tile dimensions");

        const auto colorType = png_get_color_type(png, info);
        const auto bitDepth = png_get_bit_depth(png, info);
        const auto hasTransparency = png_get_valid(png, info, PNG_INFO_tRNS);
        png_set_expand(png);
        if (bitDepth == 16)
            png_set_strip_16(png);
        if (colorType == PNG_COLOR_TYPE_GRAY || colorType == PNG_COLOR_TYPE_GRAY_ALPHA)
            png_set_gray_to_rgb(png);
        if (!(colorType & PNG_COLOR_MASK_ALPHA) && !hasTransparency)
            png_set_add_alpha(png, 0xffff, PNG_FILLER_AFTER);

        const int passes = png_set_interlace_handling(png);
        png_read_update_info(png, info);
        const std::size_t rowBytes = size * 4;
        if (png_get_rowbytes(png, info) != rowBytes || png_get_bit_depth(png, info) != 8)
            png_error(png, "Unexpected tile pixel format");

        for (int pass = 0; pass < passes; ++pass)
        {
            for (unsigned row = 0; row < size; ++row)
                png_read_row(png, pixels + (size - row - 1) * rowBytes, nullptr);
        }

        png_read_end(png, nullptr);
        png_destroy_read_struct(&png, &info, nullptr);
        return !state.scratchExhausted;
    }

    //! Decode a recognized MBTiles PNG using fixed scratch and return a lease on the decoded pixels.
    inline Result<Image::Ptr> decode(const unsigned char* input, std::size_t inputBytes)
    {
        if (inputBytes < 33 || png_get_uint_32(input + 8) != 13 || std::memcmp(input + 12, "IHDR", 4) != 0)
            return Failure(Failure::GeneralError, "Invalid MBTiles PNG header");

        const auto size = png_get_uint_32(input + 16);
        if ((size != 256 && size != 512) || size != png_get_uint_32(input + 20))
            return Failure(Failure::ResourceUnavailable, "Unsupported MBTiles PNG dimensions for raster pool");

        auto scratch = RasterPools::acquireScratch();
        if (!scratch)
            return Failure(Failure::ResourceUnavailable, "MBTiles PNG scratch pool exhausted");

        const std::size_t imageBytes = size * size * 4;
        auto pixels = RasterPools::acquireImage(imageBytes);
        if (!pixels)
            return Failure(Failure::ResourceUnavailable, "MBTiles PNG image pool exhausted");

        DecodeState state{ input, inputBytes, scratch.get(), RasterPools::scratchBytes };
        if (!readPixels(state, size, pixels.get()))
        {
            if (state.scratchExhausted)
                return Failure(Failure::ResourceUnavailable, "MBTiles PNG decode scratch exhausted");
            return Failure(Failure::GeneralError, "MBTiles PNG decode failed");
        }

        auto image = Image::createLeased(Image::R8G8B8A8_SRGB, size, size, std::move(pixels), imageBytes);
        if (!image)
            return Failure(Failure::GeneralError, "Could not wrap pooled MBTiles PNG pixels");
        return image;
    }
}
