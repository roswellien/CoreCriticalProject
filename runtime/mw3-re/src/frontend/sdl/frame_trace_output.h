#pragma once

#include "platform/frame_trace.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

#ifdef _WIN32
#include <string>
#ifndef WIN32_LEAN_AND_MEAN
#define CC_FRAME_TRACE_DEFINED_LEAN_AND_MEAN 1
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define CC_FRAME_TRACE_DEFINED_NOMINMAX 1
#define NOMINMAX
#endif
#include <windows.h>
#ifdef CC_FRAME_TRACE_DEFINED_LEAN_AND_MEAN
#undef WIN32_LEAN_AND_MEAN
#undef CC_FRAME_TRACE_DEFINED_LEAN_AND_MEAN
#endif
#ifdef CC_FRAME_TRACE_DEFINED_NOMINMAX
#undef NOMINMAX
#undef CC_FRAME_TRACE_DEFINED_NOMINMAX
#endif
#endif

namespace cc_mw3_re::frame_trace {

inline constexpr std::uint32_t kSchemaVersion = 1u;
inline constexpr std::uint32_t kLittleEndianMarker = 0x01020304u;
inline constexpr std::uint32_t kCompletionValidMagic = 0xC011EC7Du;
inline constexpr std::uint32_t kCompletionInvalidMagic = 0xBAD0F00Du;
inline constexpr std::array<std::uint8_t, 8> kHeaderMagic = {'M', 'W', '3', 'T',
                                                             'R', 'C', 'E', '\0'};
inline constexpr std::array<std::uint8_t, 8> kFooterMagic = {'M', 'W', '3', 'T',
                                                             'E', 'N', 'D', '\0'};
inline constexpr const char *kFixedTraceFileNameUtf8 = "mw3_frame_trace.bin";
#ifdef _WIN32
inline constexpr const wchar_t *kFixedTraceFileNameWide = L"mw3_frame_trace.bin";
#endif

struct SchemaField {
    const char *name;
    std::size_t offset;
    std::size_t size;
    const char *unit;
};

inline constexpr std::array<SchemaField, 16> kHeaderSchema = {{
    {"magic", 0u, 8u, "ascii"},
    {"schema_version", 8u, 4u, "version"},
    {"byte_order", 12u, 4u, "endian_marker_le"},
    {"header_bytes", 16u, 4u, "bytes"},
    {"record_bytes", 20u, 4u, "bytes"},
    {"footer_bytes", 24u, 4u, "bytes"},
    {"header_flags", 28u, 4u, "SessionFlags_mask"},
    {"host_frequency_hz", 32u, 8u, "ticks_per_second"},
    {"thread_time_frequency_hz", 40u, 8u, "ticks_per_second"},
    {"session_begin_tick", 48u, 8u, "host_ticks"},
    {"record_capacity", 56u, 8u, "records"},
    {"max_output_bytes", 64u, 8u, "bytes"},
    {"host_clock_flags", 72u, 4u, "SampleFlags_mask"},
    {"thread_clock_flags", 76u, 4u, "SampleFlags_mask"},
    {"coverage_mask", 80u, 4u, "CoverageFlags_mask"},
    {"reserved", 84u, 44u, "zero_bytes"},
}};

inline constexpr std::array<SchemaField, 17> kRecordSchema = {{
    {"event_id", 0u, 8u, "run_local_id"},
    {"parent_id", 8u, 8u, "run_local_id"},
    {"frame_id", 16u, 8u, "run_local_id"},
    {"job_id", 24u, 8u, "job_number"},
    {"submission_id", 32u, 8u, "run_local_id"},
    {"begin_tick", 40u, 8u, "unit_ticks"},
    {"end_tick", 48u, 8u, "unit_ticks"},
    {"thread_kernel_delta", 56u, 8u, "thread_time_ticks"},
    {"thread_user_delta", 64u, 8u, "thread_time_ticks"},
    {"thread_index", 72u, 4u, "run_local_thread_id"},
    {"flags", 76u, 4u, "SampleFlags_mask"},
    {"aux0", 80u, 4u, "event_numeric"},
    {"aux1", 84u, 4u, "event_numeric"},
    {"kind", 88u, 2u, "EventKind"},
    {"thread_role", 90u, 2u, "ThreadRole"},
    {"status", 92u, 2u, "EventStatus"},
    {"unit", 94u, 2u, "TickUnit"},
}};

inline constexpr std::array<SchemaField, 8> kFooterSchema = {{
    {"footer_magic", 0u, 8u, "ascii"},
    {"record_count", 8u, 8u, "records"},
    {"dropped_count", 16u, 8u, "records"},
    {"session_end_tick", 24u, 8u, "host_ticks"},
    {"session_flags", 32u, 4u, "SessionFlags_mask"},
    {"completion_state", 36u, 4u, "completion_magic"},
    {"total_file_bytes", 40u, 8u, "bytes"},
    {"reserved", 48u, 16u, "zero_bytes"},
}};

struct FileHeader {
    std::array<std::uint8_t, 8> magic = kHeaderMagic;
    std::uint32_t schema_version = kSchemaVersion;
    std::uint32_t byte_order = kLittleEndianMarker;
    std::uint32_t header_bytes = static_cast<std::uint32_t>(kFileHeaderBytes);
    std::uint32_t record_bytes = static_cast<std::uint32_t>(kRecordBytes);
    std::uint32_t footer_bytes = static_cast<std::uint32_t>(kFileFooterBytes);
    std::uint32_t header_flags = 0u;
    std::uint64_t host_frequency_hz = 0u;
    std::uint64_t thread_time_frequency_hz = 0u;
    std::uint64_t session_begin_tick = 0u;
    std::uint64_t record_capacity = 0u;
    std::uint64_t max_output_bytes = static_cast<std::uint64_t>(kMaxTraceBytes);
    std::uint32_t host_clock_flags = 0u;
    std::uint32_t thread_clock_flags = 0u;
    std::uint32_t coverage_mask = 0u;
};

struct FileFooter {
    std::array<std::uint8_t, 8> footer_magic = kFooterMagic;
    std::uint64_t record_count = 0u;
    std::uint64_t dropped_count = 0u;
    std::uint64_t session_end_tick = 0u;
    std::uint32_t session_flags = 0u;
    std::uint32_t completion_state = kCompletionInvalidMagic;
    std::uint64_t total_file_bytes = 0u;
};

enum class OutputStatus : std::uint32_t {
    Ok = 0,
    InvalidDirectory = 1,
    ReparsePointRejected = 2,
    Collision = 3,
    OpenFailed = 4,
    NotPreflighted = 5,
    RecorderNotFinalized = 6,
    RecorderInvalid = 7,
    SizeLimitExceeded = 8,
    AllocationFailed = 9,
    PartialWrite = 10,
    WriteFailed = 11,
    UnsupportedPlatform = 12,
};

struct OutputResult {
    bool ok = false;
    OutputStatus status = OutputStatus::WriteFailed;
    std::uint64_t bytes_written = 0u;
    const char *diagnostic = "frame_trace: uninitialized";
};

enum class DecodeStatus : std::uint32_t {
    Ok = 0,
    Truncated = 1,
    ExceedsLimit = 2,
    BadHeaderMagic = 3,
    UnsupportedVersion = 4,
    BadByteOrder = 5,
    LayoutMismatch = 6,
    MissingOrCorruptFooter = 7,
    LengthMismatch = 8,
};

struct DecodedTrace {
    FileHeader header{};
    FileFooter footer{};
    std::vector<TraceRecord> records;
    bool trace_valid = false;
};

namespace detail {

inline void write_le16(std::uint8_t *dst, std::uint16_t v) noexcept {
    dst[0] = static_cast<std::uint8_t>(v & 0xFFu);
    dst[1] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
}

inline void write_le32(std::uint8_t *dst, std::uint32_t v) noexcept {
    dst[0] = static_cast<std::uint8_t>(v & 0xFFu);
    dst[1] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
    dst[2] = static_cast<std::uint8_t>((v >> 16u) & 0xFFu);
    dst[3] = static_cast<std::uint8_t>((v >> 24u) & 0xFFu);
}

inline void write_le64(std::uint8_t *dst, std::uint64_t v) noexcept {
    for (std::size_t i = 0u; i < 8u; ++i) {
        dst[i] = static_cast<std::uint8_t>((v >> (i * 8u)) & 0xFFu);
    }
}

inline std::uint16_t read_le16(const std::uint8_t *src) noexcept {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(src[0]) |
                                      (static_cast<std::uint16_t>(src[1]) << 8u));
}

inline std::uint32_t read_le32(const std::uint8_t *src) noexcept {
    return static_cast<std::uint32_t>(src[0]) | (static_cast<std::uint32_t>(src[1]) << 8u) |
           (static_cast<std::uint32_t>(src[2]) << 16u) |
           (static_cast<std::uint32_t>(src[3]) << 24u);
}

inline std::uint64_t read_le64(const std::uint8_t *src) noexcept {
    std::uint64_t v = 0u;
    for (std::size_t i = 0u; i < 8u; ++i) {
        v |= static_cast<std::uint64_t>(src[i]) << (i * 8u);
    }
    return v;
}

} // namespace detail

inline void encode_header(const FileHeader &h, std::uint8_t out[kFileHeaderBytes]) noexcept {
    std::memset(out, 0, kFileHeaderBytes);
    std::memcpy(out + 0u, h.magic.data(), 8u);
    detail::write_le32(out + 8u, h.schema_version);
    detail::write_le32(out + 12u, h.byte_order);
    detail::write_le32(out + 16u, h.header_bytes);
    detail::write_le32(out + 20u, h.record_bytes);
    detail::write_le32(out + 24u, h.footer_bytes);
    detail::write_le32(out + 28u, h.header_flags);
    detail::write_le64(out + 32u, h.host_frequency_hz);
    detail::write_le64(out + 40u, h.thread_time_frequency_hz);
    detail::write_le64(out + 48u, h.session_begin_tick);
    detail::write_le64(out + 56u, h.record_capacity);
    detail::write_le64(out + 64u, h.max_output_bytes);
    detail::write_le32(out + 72u, h.host_clock_flags);
    detail::write_le32(out + 76u, h.thread_clock_flags);
    detail::write_le32(out + 80u, h.coverage_mask);
}

inline void decode_header(const std::uint8_t in[kFileHeaderBytes], FileHeader &h) noexcept {
    std::memcpy(h.magic.data(), in + 0u, 8u);
    h.schema_version = detail::read_le32(in + 8u);
    h.byte_order = detail::read_le32(in + 12u);
    h.header_bytes = detail::read_le32(in + 16u);
    h.record_bytes = detail::read_le32(in + 20u);
    h.footer_bytes = detail::read_le32(in + 24u);
    h.header_flags = detail::read_le32(in + 28u);
    h.host_frequency_hz = detail::read_le64(in + 32u);
    h.thread_time_frequency_hz = detail::read_le64(in + 40u);
    h.session_begin_tick = detail::read_le64(in + 48u);
    h.record_capacity = detail::read_le64(in + 56u);
    h.max_output_bytes = detail::read_le64(in + 64u);
    h.host_clock_flags = detail::read_le32(in + 72u);
    h.thread_clock_flags = detail::read_le32(in + 76u);
    h.coverage_mask = detail::read_le32(in + 80u);
}

inline void encode_record(const TraceRecord &r, std::uint8_t out[kRecordBytes]) noexcept {
    detail::write_le64(out + 0u, r.event_id);
    detail::write_le64(out + 8u, r.parent_id);
    detail::write_le64(out + 16u, r.frame_id);
    detail::write_le64(out + 24u, r.job_id);
    detail::write_le64(out + 32u, r.submission_id);
    detail::write_le64(out + 40u, r.begin_tick);
    detail::write_le64(out + 48u, r.end_tick);
    detail::write_le64(out + 56u, r.thread_kernel_delta);
    detail::write_le64(out + 64u, r.thread_user_delta);
    detail::write_le32(out + 72u, r.thread_index);
    detail::write_le32(out + 76u, r.flags);
    detail::write_le32(out + 80u, r.aux0);
    detail::write_le32(out + 84u, r.aux1);
    detail::write_le16(out + 88u, r.kind);
    detail::write_le16(out + 90u, r.thread_role);
    detail::write_le16(out + 92u, r.status);
    detail::write_le16(out + 94u, r.unit);
}

inline void decode_record(const std::uint8_t in[kRecordBytes], TraceRecord &r) noexcept {
    r.event_id = detail::read_le64(in + 0u);
    r.parent_id = detail::read_le64(in + 8u);
    r.frame_id = detail::read_le64(in + 16u);
    r.job_id = detail::read_le64(in + 24u);
    r.submission_id = detail::read_le64(in + 32u);
    r.begin_tick = detail::read_le64(in + 40u);
    r.end_tick = detail::read_le64(in + 48u);
    r.thread_kernel_delta = detail::read_le64(in + 56u);
    r.thread_user_delta = detail::read_le64(in + 64u);
    r.thread_index = detail::read_le32(in + 72u);
    r.flags = detail::read_le32(in + 76u);
    r.aux0 = detail::read_le32(in + 80u);
    r.aux1 = detail::read_le32(in + 84u);
    r.kind = detail::read_le16(in + 88u);
    r.thread_role = detail::read_le16(in + 90u);
    r.status = detail::read_le16(in + 92u);
    r.unit = detail::read_le16(in + 94u);
}

inline void encode_footer(const FileFooter &f, std::uint8_t out[kFileFooterBytes]) noexcept {
    std::memset(out, 0, kFileFooterBytes);
    std::memcpy(out + 0u, f.footer_magic.data(), 8u);
    detail::write_le64(out + 8u, f.record_count);
    detail::write_le64(out + 16u, f.dropped_count);
    detail::write_le64(out + 24u, f.session_end_tick);
    detail::write_le32(out + 32u, f.session_flags);
    detail::write_le32(out + 36u, f.completion_state);
    detail::write_le64(out + 40u, f.total_file_bytes);
}

inline void decode_footer(const std::uint8_t in[kFileFooterBytes], FileFooter &f) noexcept {
    std::memcpy(f.footer_magic.data(), in + 0u, 8u);
    f.record_count = detail::read_le64(in + 8u);
    f.dropped_count = detail::read_le64(in + 16u);
    f.session_end_tick = detail::read_le64(in + 24u);
    f.session_flags = detail::read_le32(in + 32u);
    f.completion_state = detail::read_le32(in + 36u);
    f.total_file_bytes = detail::read_le64(in + 40u);
}

using WriteSinkFn = bool (*)(void *context, const std::uint8_t *data, std::size_t size,
                             std::size_t *out_written) noexcept;

inline OutputResult serialize_trace(const Recorder &recorder, WriteSinkFn sink,
                                    void *sink_context) noexcept {
    if (sink == nullptr) {
        return {false, OutputStatus::WriteFailed, 0u, "frame_trace: null write sink"};
    }
    if (!recorder.is_finalized()) {
        return {false, OutputStatus::RecorderNotFinalized, 0u,
                "frame_trace: recorder not finalized"};
    }

    const std::size_t count = recorder.published_record_count();
    if (count > kMaxRecordCapacity) {
        return {false, OutputStatus::SizeLimitExceeded, 0u,
                "frame_trace: record count exceeds 64 MiB cap"};
    }
    const std::uint64_t total_bytes =
        static_cast<std::uint64_t>(kFileHeaderBytes) +
        static_cast<std::uint64_t>(count) * static_cast<std::uint64_t>(kRecordBytes) +
        static_cast<std::uint64_t>(kFileFooterBytes);
    if (total_bytes > static_cast<std::uint64_t>(kMaxTraceBytes)) {
        return {false, OutputStatus::SizeLimitExceeded, 0u,
                "frame_trace: output exceeds 64 MiB cap"};
    }

    std::unique_ptr<std::uint8_t[]> scratch(new (std::nothrow) std::uint8_t[kWriterScratchBytes]);
    if (!scratch) {
        return {false, OutputStatus::AllocationFailed, 0u,
                "frame_trace: writer scratch allocation failed"};
    }

    std::uint64_t total_written = 0u;
    auto write_chunk = [&](const std::uint8_t *buf, std::size_t len, OutputResult &err) -> bool {
        std::size_t written = 0u;
        const bool ok = sink(sink_context, buf, len, &written);
        total_written += static_cast<std::uint64_t>(written);
        if (!ok || written != len) {
            const bool partial =
                (written > 0u && written < len) || (total_written > 0u && total_written < total_bytes);
            err = {false, partial ? OutputStatus::PartialWrite : OutputStatus::WriteFailed,
                   total_written,
                   partial ? "frame_trace: partial write (truncated output)"
                           : "frame_trace: write failed"};
            return false;
        }
        return true;
    };

    const ClockSource &clocks = recorder.clock_source();
    FileHeader header{};
    header.header_flags = recorder.session_flags();
    header.host_frequency_hz = clocks.host_frequency_hz;
    header.thread_time_frequency_hz = clocks.thread_time_frequency_hz;
    header.session_begin_tick = recorder.session_begin_tick();
    header.record_capacity = static_cast<std::uint64_t>(recorder.capacity());
    header.max_output_bytes = static_cast<std::uint64_t>(kMaxTraceBytes);
    header.host_clock_flags = clocks.host_flags;
    header.thread_clock_flags = clocks.thread_time_flags;
    header.coverage_mask = recorder.coverage_mask();

    OutputResult failure{};
    encode_header(header, scratch.get());
    if (!write_chunk(scratch.get(), kFileHeaderBytes, failure)) {
        return failure;
    }

    const TraceRecord *records = recorder.records();
    const std::size_t records_per_chunk = kWriterScratchBytes / kRecordBytes;
    std::size_t index = 0u;
    while (index < count) {
        const std::size_t remaining = count - index;
        const std::size_t batch = remaining < records_per_chunk ? remaining : records_per_chunk;
        for (std::size_t i = 0u; i < batch; ++i) {
            encode_record(records[index + i], scratch.get() + i * kRecordBytes);
        }
        if (!write_chunk(scratch.get(), batch * kRecordBytes, failure)) {
            return failure;
        }
        index += batch;
    }

    FileFooter footer{};
    footer.record_count = static_cast<std::uint64_t>(count);
    footer.dropped_count = recorder.dropped_count();
    footer.session_end_tick = recorder.session_end_tick();
    footer.session_flags = recorder.session_flags();
    footer.completion_state =
        recorder.is_invalid() ? kCompletionInvalidMagic : kCompletionValidMagic;
    footer.total_file_bytes = total_bytes;

    encode_footer(footer, scratch.get());
    if (!write_chunk(scratch.get(), kFileFooterBytes, failure)) {
        return failure;
    }

    if (recorder.is_invalid()) {
        return {false, OutputStatus::RecorderInvalid, total_written,
                "frame_trace: serialized trace marked invalid"};
    }
    return {true, OutputStatus::Ok, total_written, "frame_trace: write complete"};
}

inline DecodeStatus decode_trace_bytes(const std::uint8_t *data, std::size_t size,
                                       DecodedTrace &out) {
    out = DecodedTrace{};
    if (data == nullptr || size < kFileHeaderBytes + kFileFooterBytes) {
        return DecodeStatus::Truncated;
    }
    if (size > kMaxTraceBytes) {
        return DecodeStatus::ExceedsLimit;
    }

    decode_header(data, out.header);
    if (out.header.magic != kHeaderMagic) {
        return DecodeStatus::BadHeaderMagic;
    }
    if (out.header.schema_version != kSchemaVersion) {
        return DecodeStatus::UnsupportedVersion;
    }
    if (out.header.byte_order != kLittleEndianMarker) {
        return DecodeStatus::BadByteOrder;
    }
    if (out.header.header_bytes != kFileHeaderBytes || out.header.record_bytes != kRecordBytes ||
        out.header.footer_bytes != kFileFooterBytes) {
        return DecodeStatus::LayoutMismatch;
    }

    decode_footer(data + (size - kFileFooterBytes), out.footer);
    if (out.footer.footer_magic != kFooterMagic) {
        return DecodeStatus::MissingOrCorruptFooter;
    }

    const std::size_t payload_bytes = size - kFileHeaderBytes - kFileFooterBytes;
    if ((payload_bytes % kRecordBytes) != 0u) {
        return DecodeStatus::LengthMismatch;
    }
    const std::uint64_t payload_records = static_cast<std::uint64_t>(payload_bytes / kRecordBytes);
    if (out.footer.record_count != payload_records ||
        out.footer.total_file_bytes != static_cast<std::uint64_t>(size)) {
        return DecodeStatus::LengthMismatch;
    }

    out.records.resize(static_cast<std::size_t>(payload_records));
    for (std::size_t i = 0u; i < out.records.size(); ++i) {
        decode_record(data + kFileHeaderBytes + i * kRecordBytes, out.records[i]);
    }

    const bool finalized =
        (out.footer.session_flags & to_mask(SessionFlags::Finalized)) != 0u;
    const bool invalid = (out.footer.session_flags & to_mask(SessionFlags::Invalid)) != 0u;
    out.trace_valid =
        finalized && !invalid && out.footer.completion_state == kCompletionValidMagic;
    return DecodeStatus::Ok;
}

#ifdef _WIN32

namespace win32_detail {

inline bool qpc_now(void *, std::uint64_t *out_ticks) noexcept {
    if (out_ticks == nullptr) {
        return false;
    }
    LARGE_INTEGER counter{};
    if (!QueryPerformanceCounter(&counter) || counter.QuadPart < 0) {
        return false;
    }
    *out_ticks = static_cast<std::uint64_t>(counter.QuadPart);
    return true;
}

inline std::uint64_t filetime_to_u64(const FILETIME &ft) noexcept {
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32u) |
           static_cast<std::uint64_t>(ft.dwLowDateTime);
}

inline bool thread_time_now(void *, ThreadTimeSample *out_sample) noexcept {
    if (out_sample == nullptr) {
        return false;
    }
    FILETIME creation{};
    FILETIME exit_time{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetThreadTimes(GetCurrentThread(), &creation, &exit_time, &kernel, &user)) {
        out_sample->kernel_ticks = 0u;
        out_sample->user_ticks = 0u;
        out_sample->flags =
            to_mask(SampleFlags::ClockReadFailed) | to_mask(SampleFlags::Uncertain);
        return false;
    }
    out_sample->kernel_ticks = filetime_to_u64(kernel);
    out_sample->user_ticks = filetime_to_u64(user);
    out_sample->flags =
        to_mask(SampleFlags::CoarseGranularity) | to_mask(SampleFlags::Uncertain);
    return true;
}

inline bool write_handle_sink(void *context, const std::uint8_t *data, std::size_t size,
                              std::size_t *out_written) noexcept {
    HANDLE handle = *static_cast<HANDLE *>(context);
    std::size_t total = 0u;
    while (total < size) {
        const std::size_t remaining = size - total;
        const DWORD chunk = remaining > 0x40000000u ? 0x40000000u : static_cast<DWORD>(remaining);
        DWORD written = 0u;
        if (!WriteFile(handle, data + total, chunk, &written, nullptr) || written == 0u) {
            if (out_written != nullptr) {
                *out_written = total + static_cast<std::size_t>(written);
            }
            return false;
        }
        total += static_cast<std::size_t>(written);
    }
    if (out_written != nullptr) {
        *out_written = total;
    }
    return true;
}

using DriveTypeFn = UINT (*)(const wchar_t *) noexcept;

inline bool is_ascii_alpha(wchar_t c) noexcept {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

inline bool is_path_sep(wchar_t c) noexcept { return c == L'\\' || c == L'/'; }

inline bool is_invalid_component_char(wchar_t c) noexcept {
    return c < 0x20 || c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'|' ||
           c == L'?' || c == L'*';
}

inline bool is_allowed_local_drive_type(UINT drive_type) noexcept {
    return drive_type == DRIVE_FIXED || drive_type == DRIVE_REMOVABLE ||
           drive_type == DRIVE_RAMDISK;
}

inline UINT query_drive_type(const wchar_t *root) noexcept { return GetDriveTypeW(root); }

// Returns 0 on success, 1 on invalid/ambiguous path, 2 on allocation failure.
inline int parse_local_directory_path(const wchar_t *path, std::wstring &out_root,
                                      std::vector<std::wstring> &out_components) noexcept {
    out_root.clear();
    out_components.clear();
    if (path == nullptr || !is_ascii_alpha(path[0]) || path[1] != L':' || !is_path_sep(path[2])) {
        return 1;
    }
    const wchar_t drive =
        (path[0] >= L'a' && path[0] <= L'z') ? static_cast<wchar_t>(path[0] - L'a' + L'A') : path[0];
    try {
        out_root.assign(1u, drive);
        out_root.append(L":\\");
    } catch (...) {
        return 2;
    }

    std::size_t i = 3u;
    if (path[i] == L'\0') {
        return 0;
    }
    if (is_path_sep(path[i])) {
        return 1;
    }

    while (path[i] != L'\0') {
        const std::size_t start = i;
        while (path[i] != L'\0' && !is_path_sep(path[i])) {
            if (i >= 32767u || is_invalid_component_char(path[i])) {
                return 1;
            }
            ++i;
        }
        const std::size_t len = i - start;
        if (len == 0u) {
            return 1;
        }
        const wchar_t last = path[start + len - 1u];
        if (last == L'.' || last == L' ') {
            return 1;
        }
        try {
            out_components.emplace_back(path + start, len);
        } catch (...) {
            return 2;
        }
        if (is_path_sep(path[i])) {
            ++i;
            if (path[i] != L'\0' && is_path_sep(path[i])) {
                return 1;
            }
        }
    }
    return 0;
}

struct HandleGuardList {
    std::vector<HANDLE> handles;

    ~HandleGuardList() noexcept {
        for (std::size_t i = handles.size(); i > 0u; --i) {
            if (handles[i - 1u] != INVALID_HANDLE_VALUE) {
                CloseHandle(handles[i - 1u]);
            }
        }
    }

    bool push(HANDLE h) noexcept {
        try {
            handles.push_back(h);
            return true;
        } catch (...) {
            if (h != INVALID_HANDLE_VALUE) {
                CloseHandle(h);
            }
            return false;
        }
    }
};

} // namespace win32_detail

inline ClockSource make_windows_clock_source() noexcept {
    ClockSource cs{};
    LARGE_INTEGER freq{};
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
        cs.host_now = &win32_detail::qpc_now;
        cs.host_frequency_hz = static_cast<std::uint64_t>(freq.QuadPart);
        cs.host_flags = 0u;
    } else {
        cs.host_now = nullptr;
        cs.host_frequency_hz = 0u;
        cs.host_flags = to_mask(SampleFlags::UnsupportedClock) | to_mask(SampleFlags::Uncertain);
    }

    cs.thread_time = &win32_detail::thread_time_now;
    cs.thread_time_frequency_hz = 10000000ULL; // Windows FILETIME: 100-nanosecond ticks.
    cs.thread_time_flags =
        to_mask(SampleFlags::CoarseGranularity) | to_mask(SampleFlags::Uncertain);
    return cs;
}

// Preflights an exclusive, non-overwriting fixed-name file in a fresh local directory.
// Performs zero file writes while measuring; serializes only on write_and_close().
class TraceOutputFile {
  public:
    TraceOutputFile() noexcept = default;
    ~TraceOutputFile() noexcept { close(); }

    TraceOutputFile(const TraceOutputFile &) = delete;
    TraceOutputFile &operator=(const TraceOutputFile &) = delete;

    bool is_open() const noexcept { return handle_ != INVALID_HANDLE_VALUE; }

    OutputResult preflight(const wchar_t *directory_path) noexcept {
        return preflight_with_drive_type(directory_path, &win32_detail::query_drive_type);
    }

    OutputResult preflight_with_drive_type(const wchar_t *directory_path,
                                           win32_detail::DriveTypeFn drive_type_fn) noexcept {
        close();
        if (drive_type_fn == nullptr) {
            return {false, OutputStatus::InvalidDirectory, 0u,
                    "frame_trace: invalid drive type query"};
        }

        std::wstring current_path;
        std::vector<std::wstring> components;
        const int parse_rc =
            win32_detail::parse_local_directory_path(directory_path, current_path, components);
        if (parse_rc == 2) {
            return {false, OutputStatus::AllocationFailed, 0u,
                    "frame_trace: destination path allocation failed"};
        }
        if (parse_rc != 0) {
            return {false, OutputStatus::InvalidDirectory, 0u,
                    "frame_trace: invalid or non-local write directory"};
        }

        if (!win32_detail::is_allowed_local_drive_type(drive_type_fn(current_path.c_str()))) {
            return {false, OutputStatus::InvalidDirectory, 0u,
                    "frame_trace: non-local drive rejected"};
        }

        win32_detail::HandleGuardList pinned_dirs;
        try {
            pinned_dirs.handles.reserve(components.size() + 1u);
        } catch (...) {
            return {false, OutputStatus::AllocationFailed, 0u,
                    "frame_trace: directory handle table allocation failed"};
        }

        auto pin_dir = [&](const wchar_t *dir_path, OutputResult &err) noexcept -> bool {
            HANDLE h = CreateFileW(dir_path, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                                   FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
                                   nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                err = {false, OutputStatus::InvalidDirectory, 0u,
                       "frame_trace: write directory does not exist"};
                return false;
            }
            if (!pinned_dirs.push(h)) {
                err = {false, OutputStatus::AllocationFailed, 0u,
                       "frame_trace: directory handle tracking failed"};
                return false;
            }
            BY_HANDLE_FILE_INFORMATION info{};
            if (!GetFileInformationByHandle(h, &info) || GetFileType(h) != FILE_TYPE_DISK) {
                err = {false, OutputStatus::InvalidDirectory, 0u,
                       "frame_trace: failed to inspect write directory handle"};
                return false;
            }
            if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) {
                err = {false, OutputStatus::ReparsePointRejected, 0u,
                       "frame_trace: write directory reparse point rejected"};
                return false;
            }
            if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0u) {
                err = {false, OutputStatus::InvalidDirectory, 0u,
                       "frame_trace: write directory path component is not a directory"};
                return false;
            }
            return true;
        };

        OutputResult walk_err{};
        if (!pin_dir(current_path.c_str(), walk_err)) {
            return walk_err;
        }
        for (std::size_t idx = 0u; idx < components.size(); ++idx) {
            try {
                if (idx > 0u) {
                    current_path.push_back(L'\\');
                }
                current_path.append(components[idx]);
            } catch (...) {
                return {false, OutputStatus::AllocationFailed, 0u,
                        "frame_trace: destination path allocation failed"};
            }
            if (!pin_dir(current_path.c_str(), walk_err)) {
                return walk_err;
            }
        }

        std::wstring full_path;
        try {
            full_path = current_path;
            if (!full_path.empty() && full_path.back() != L'\\') {
                full_path.push_back(L'\\');
            }
            full_path.append(kFixedTraceFileNameWide);
        } catch (...) {
            return {false, OutputStatus::AllocationFailed, 0u,
                    "frame_trace: destination path allocation failed"};
        }

        const DWORD existing_attrs = GetFileAttributesW(full_path.c_str());
        if (existing_attrs != INVALID_FILE_ATTRIBUTES) {
            if ((existing_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) {
                return {false, OutputStatus::ReparsePointRejected, 0u,
                        "frame_trace: destination reparse point rejected"};
            }
            return {false, OutputStatus::Collision, 0u,
                    "frame_trace: destination file already exists"};
        }

        HANDLE h = CreateFileW(full_path.c_str(), GENERIC_WRITE, 0u, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD err = GetLastError();
            if (err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS) {
                return {false, OutputStatus::Collision, 0u,
                        "frame_trace: destination file already exists"};
            }
            return {false, OutputStatus::OpenFailed, 0u,
                    "frame_trace: failed to create exclusive trace file"};
        }

        handle_ = h;
        return {true, OutputStatus::Ok, 0u, "frame_trace: preflight ok"};
    }

    OutputResult preflight_utf8(const char *directory_path_utf8) noexcept {
        close();
        if (directory_path_utf8 == nullptr || directory_path_utf8[0] == '\0') {
            return {false, OutputStatus::InvalidDirectory, 0u,
                    "frame_trace: empty write directory"};
        }
        const int needed =
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, directory_path_utf8, -1, nullptr, 0);
        if (needed <= 1 || needed > 32767) {
            return {false, OutputStatus::InvalidDirectory, 0u,
                    "frame_trace: invalid UTF-8 write directory"};
        }
        std::wstring wide_dir;
        try {
            wide_dir.resize(static_cast<std::size_t>(needed));
        } catch (...) {
            return {false, OutputStatus::AllocationFailed, 0u,
                    "frame_trace: directory buffer allocation failed"};
        }
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, directory_path_utf8, -1,
                                wide_dir.data(), needed) != needed) {
            return {false, OutputStatus::InvalidDirectory, 0u,
                    "frame_trace: failed to convert UTF-8 write directory"};
        }
        if (!wide_dir.empty() && wide_dir.back() == L'\0') {
            wide_dir.pop_back();
        }
        return preflight(wide_dir.c_str());
    }

    OutputResult write_and_close(const Recorder &recorder) noexcept {
        if (handle_ == INVALID_HANDLE_VALUE) {
            return {false, OutputStatus::NotPreflighted, 0u,
                    "frame_trace: output file not preflighted"};
        }
        OutputResult result =
            serialize_trace(recorder, &win32_detail::write_handle_sink, &handle_);
        if (result.bytes_written > 0u && !FlushFileBuffers(handle_)) {
            result.ok = false;
            result.status = OutputStatus::WriteFailed;
            result.diagnostic = "frame_trace: flush failed";
        }
        close();
        return result;
    }

    void close() noexcept {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
    }

  private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
};

#endif // _WIN32

} // namespace cc_mw3_re::frame_trace
