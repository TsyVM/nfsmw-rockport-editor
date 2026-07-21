#include "formats/TroughBoundary.h"
#include "core/BINFile.h"
#include "core/ChunkReader.h"
#include "core/StringHash.h"
#include "core/Logger.h"

namespace nfsmw {

namespace {
// Fixed byte size of a segment payload preamble before the point array:
//   zero(8) + name[80] + flags[8] + bbox(16) + pointCount(4) = 116 bytes.
constexpr uint32_t kPreambleBytes = 116;
constexpr size_t   kNameField     = 80;
} // namespace

Result<TroughBoundary> TroughBoundaryParser::Parse(std::span<const uint8_t> data) {
    TroughBoundary out;
    BinaryReader r(data);

    while (r.Remaining() >= 8) {
        const size_t recStart = r.Pos();
        const uint32_t magic = r.ReadU32();
        const uint32_t payloadSize = r.ReadU32();

        if (magic != ChunkID::TroughBoundarySegment) {
            // Not a boundary record — bail (trailing padding or unknown tail).
            ++out.skippedRecords;
            break;
        }
        // Payload must at least hold the preamble and stay within the buffer.
        if (payloadSize < kPreambleBytes || r.Remaining() < payloadSize) {
            ++out.skippedRecords;
            break;
        }

        // Carve the payload and read its fields with a bounded sub-reader.
        std::span<const uint8_t> payload = r.ReadBytes(payloadSize);
        BinaryReader p(payload);

        TroughSegment seg;
        seg.fileOffset  = recStart;
        seg.payloadSize = payloadSize;

        p.Skip(8);                                // +0x00 (payload-relative): two zero u32
        seg.name = p.ReadString(kNameField);      // +0x08: name[80]
        seg.nameHash = JoaatHash(seg.name);
        for (auto& b : seg.flags) b = p.ReadU8(); // +0x58: flags[8]

        const float minX = p.ReadFloat();         // +0x60: 2D bbox (X,Y)
        const float minY = p.ReadFloat();
        const float maxX = p.ReadFloat();
        const float maxY = p.ReadFloat();
        seg.bboxMin = { minX, minY };
        seg.bboxMax = { maxX, maxY };

        const uint32_t pointCount = p.ReadU32();  // +0x70
        // Cross-check the self-describing size; guard against a corrupt count.
        const uint32_t expected = kPreambleBytes + pointCount * 8u;
        if (expected != payloadSize) {
            LOG_WARN("TroughBoundary '{}': size {} != 116+{}*8 ({})",
                     seg.name, payloadSize, pointCount, expected);
        }
        const uint32_t safeCount =
            std::min<uint32_t>(pointCount, (uint32_t)(p.Remaining() / 8));
        seg.points.reserve(safeCount);
        for (uint32_t i = 0; i < safeCount; ++i)
            seg.points.push_back(p.ReadVec2());

        // Accumulate world bounds (top-down; ground plane Z=0 in the Z-up world).
        out.worldBounds.Expand(glm::vec3(seg.bboxMin, 0.0f));
        out.worldBounds.Expand(glm::vec3(seg.bboxMax, 0.0f));

        HashResolver::Instance().RegisterHash(seg.nameHash, seg.name);
        out.segments.push_back(std::move(seg));
    }

    if (out.segments.empty())
        return Result<TroughBoundary>::Err("no TroughBoundary segments found");
    return Result<TroughBoundary>::Ok(std::move(out));
}

Result<TroughBoundary> TroughBoundaryParser::Load(const std::string& path) {
    BINFile file;
    if (auto r = file.Load(path); !r)
        return Result<TroughBoundary>::Err(r.error);
    return Parse(file.Data());
}

} // namespace nfsmw
