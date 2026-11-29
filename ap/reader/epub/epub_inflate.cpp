#include "epub_zip.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>

#include "miniz.h"
#include "pal/pal_time.h"

#ifdef READER_PLATFORM_BK
#include "pal/pal_mem.h"
#endif

namespace reader::epub {
namespace {

constexpr size_t kInputSize = 16 * 1024;
// tinfl keeps back-references in this exact-size sliding dictionary; the
// decompressor writes into it and the caller must preserve the ring offset.
constexpr size_t kOutputSize = TINFL_LZ_DICT_SIZE;

struct InflateState {
  tinfl_decompressor decomp;
  uint8_t input[kInputSize];
  uint8_t output[kOutputSize];
};

InflateState* alloc_state() {
#ifdef READER_PLATFORM_BK
  auto* state = static_cast<InflateState*>(pal_psram_malloc(sizeof(InflateState)));
  if (state == nullptr) {
    state = static_cast<InflateState*>(pal_internal_malloc(sizeof(InflateState)));
  }
  return state;
#else
  return static_cast<InflateState*>(std::malloc(sizeof(InflateState)));
#endif
}

void free_state(InflateState* state) {
#ifdef READER_PLATFORM_BK
  pal_psram_free(state);
#else
  std::free(state);
#endif
}

}  // namespace

Status inflate_entry(const ZipIo& io, const ZipEntry& entry, ZipSink sink,
                     void* ctx, bool verify) {
  if (entry.method != 8) return Status::Unsupported;
  uint64_t data_offset = 0;
  const Status offset_status = zip_entry_data_offset(io, entry, data_offset);
  if (offset_status != Status::Ok) return offset_status;

  // ~49 KiB: never on the 12 KiB app task stack. Prefer PSRAM, fall back to
  // internal RAM on boards without it.
  InflateState* state = alloc_state();
  if (state == nullptr) return Status::NoMemory;

  tinfl_init(&state->decomp);
  size_t input_pos = 0;
  size_t input_size = 0;
  uint64_t file_offset = data_offset;
  uint64_t remaining = entry.compressed_size;
  size_t output_pos = 0;
  uint64_t produced = 0;
  uint32_t crc = 0;
  int64_t last_yield = pal_now_us();
  Status result = Status::Ok;

  for (;;) {
    if (input_pos == input_size && remaining != 0) {
      const size_t want = static_cast<size_t>(std::min<uint64_t>(remaining, kInputSize));
      const size_t got = zip_read(io, file_offset, state->input, want);
      if (got != want) {
        result = Status::BadZip;
        break;
      }
      input_pos = 0;
      input_size = got;
      file_offset += got;
      remaining -= got;
    }

    size_t in_used = input_size - input_pos;
    size_t out_used = kOutputSize - output_pos;
    const mz_uint32 flags = remaining != 0 ? TINFL_FLAG_HAS_MORE_INPUT : 0;
    const tinfl_status status = tinfl_decompress(
        &state->decomp, state->input + input_pos, &in_used, state->output,
        state->output + output_pos, &out_used, flags);
    input_pos += in_used;

    if (out_used != 0) {
      if (verify) crc = crc32_update(crc, state->output + output_pos, out_used);
      produced += out_used;
      if (produced > entry.uncompressed_size) {
        result = Status::BadZip;
        break;
      }
      if (!sink(ctx, state->output + output_pos, out_used)) {
        result = Status::Aborted;
        break;
      }
      output_pos = (output_pos + out_used) & (kOutputSize - 1);
    }

    if (status == TINFL_STATUS_DONE) break;
    if (status == TINFL_STATUS_NEEDS_MORE_INPUT) {
      if (remaining == 0 && input_pos == input_size) {
        result = Status::BadZip;  // truncated deflate stream
        break;
      }
    } else if (status != TINFL_STATUS_HAS_MORE_OUTPUT) {
      result = Status::BadZip;
      break;
    }

    if (pal_now_us() - last_yield >= 100000) {
      last_yield = pal_now_us();
      pal_delay_ms(1);
    }
  }

  free_state(state);
  if (result != Status::Ok) return result;
  if (produced != entry.uncompressed_size) return Status::BadZip;
  if (verify && crc != entry.crc) return Status::BadZip;
  return Status::Ok;
}

}  // namespace reader::epub
