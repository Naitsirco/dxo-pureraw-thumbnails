#pragma once

#include <windows.h>
#include <cstdint>
#include <cstring>

struct ByteBuffer {
    uint8_t* data = nullptr;
    size_t size = 0;

    ByteBuffer() = default;
    ~ByteBuffer() { clear(); }

    ByteBuffer(const ByteBuffer&) = delete;
    ByteBuffer& operator=(const ByteBuffer&) = delete;

    ByteBuffer(ByteBuffer&& other) noexcept : data(other.data), size(other.size) {
        other.data = nullptr;
        other.size = 0;
    }

    ByteBuffer& operator=(ByteBuffer&& other) noexcept {
        if (this != &other) {
            clear();
            data = other.data;
            size = other.size;
            other.data = nullptr;
            other.size = 0;
        }
        return *this;
    }

    bool resize(size_t newSize) {
        if (newSize == 0) {
            clear();
            return true;
        }
        void* p = data
            ? HeapReAlloc(GetProcessHeap(), 0, data, newSize)
            : HeapAlloc(GetProcessHeap(), 0, newSize);
        if (!p) return false;
        data = static_cast<uint8_t*>(p);
        size = newSize;
        return true;
    }

    void shrink(size_t newSize) {
        if (newSize < size) size = newSize;
    }

    void clear() {
        if (data) {
            HeapFree(GetProcessHeap(), 0, data);
            data = nullptr;
        }
        size = 0;
    }
};

struct DNGPreview {
    ByteBuffer jpegData;
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t orientation = 1;
    bool valid = false;
};

class DNGParser {
public:
    typedef bool (*ReadCallback)(void* ctx, uint64_t offset, void* buffer, size_t length);

private:
    ReadCallback m_readFn = nullptr;
    void* m_ctx = nullptr;
    uint64_t m_fileSize = 0;
    bool m_littleEndian = true;
    bool m_bigTiff = false;
    bool m_headerValid = false;

    bool readAt(uint64_t offset, void* buffer, size_t length) const {
        if (!m_readFn || offset > m_fileSize || length > m_fileSize - offset)
            return false;
        return m_readFn(m_ctx, offset, buffer, length);
    }

    bool read16(uint64_t offset, uint16_t& out) const {
        uint8_t b[2];
        if (!readAt(offset, b, 2)) return false;
        out = m_littleEndian
            ? static_cast<uint16_t>(b[0] | (b[1] << 8))
            : static_cast<uint16_t>((b[0] << 8) | b[1]);
        return true;
    }

    bool read32(uint64_t offset, uint32_t& out) const {
        uint16_t a = 0, b = 0;
        if (!read16(offset, a) || !read16(offset + 2, b)) return false;
        out = m_littleEndian
            ? (static_cast<uint32_t>(a) | (static_cast<uint32_t>(b) << 16))
            : ((static_cast<uint32_t>(a) << 16) | static_cast<uint32_t>(b));
        return true;
    }

    bool read64(uint64_t offset, uint64_t& out) const {
        uint32_t a = 0, b = 0;
        if (!read32(offset, a) || !read32(offset + 4, b)) return false;
        out = m_littleEndian
            ? (static_cast<uint64_t>(a) | (static_cast<uint64_t>(b) << 32))
            : ((static_cast<uint64_t>(a) << 32) | static_cast<uint64_t>(b));
        return true;
    }

    struct Tag {
        uint16_t type = 0;
        uint64_t count = 0;
        uint64_t valueOrOffset = 0;
        uint64_t valuePos = 0;
        bool found = false;
    };

    Tag findTag(uint64_t ifd, uint16_t wanted) const {
        Tag empty;
        uint64_t count = 0;
        if (m_bigTiff) {
            if (!read64(ifd, count)) return empty;
        } else {
            uint16_t c16 = 0;
            if (!read16(ifd, c16)) return empty;
            count = c16;
        }
        if (count > 4096) return empty;

        uint64_t entrySize = m_bigTiff ? 20 : 12;
        uint64_t base = ifd + (m_bigTiff ? 8 : 2);

        for (uint64_t i = 0; i < count; ++i) {
            uint64_t pos = base + i * entrySize;
            uint16_t tagId = 0;
            if (!read16(pos, tagId)) return empty;
            if (tagId == wanted) {
                Tag t;
                if (!read16(pos + 2, t.type)) return empty;
                if (m_bigTiff) {
                    if (!read64(pos + 4, t.count) || !read64(pos + 12, t.valueOrOffset))
                        return empty;
                    t.valuePos = pos + 12;
                } else {
                    uint32_t c32 = 0, v32 = 0;
                    if (!read32(pos + 4, c32) || !read32(pos + 8, v32))
                        return empty;
                    t.count = c32;
                    t.valueOrOffset = v32;
                    t.valuePos = pos + 8;
                }
                t.found = true;
                return t;
            }
        }
        return empty;
    }

    size_t readValues(const Tag& t, uint64_t* outArr, size_t maxItems) const {
        if (!t.found || t.count == 0 || t.count > 4096)
            return 0;

        uint64_t elemSize = 0;
        if (t.type == 3) elemSize = 2;
        else if (t.type == 4 || t.type == 13) elemSize = 4;
        else if (t.type == 16 || t.type == 18) elemSize = 8;
        else return 0;

        uint64_t inlineLimit = m_bigTiff ? 8 : 4;
        uint64_t bytes = t.count * elemSize;
        uint64_t offset = (bytes <= inlineLimit) ? t.valuePos : t.valueOrOffset;

        size_t n = (t.count < maxItems) ? static_cast<size_t>(t.count) : maxItems;
        for (size_t i = 0; i < n; ++i) {
            uint64_t pos = offset + static_cast<uint64_t>(i) * elemSize;
            if (elemSize == 2) {
                uint16_t v = 0;
                if (!read16(pos, v)) return i;
                outArr[i] = v;
            } else if (elemSize == 4) {
                uint32_t v = 0;
                if (!read32(pos, v)) return i;
                outArr[i] = v;
            } else {
                uint64_t v = 0;
                if (!read64(pos, v)) return i;
                outArr[i] = v;
            }
        }
        return n;
    }

    uint64_t firstValue(uint64_t ifd, uint16_t tag) const {
        uint64_t v = 0;
        return (readValues(findTag(ifd, tag), &v, 1) == 1) ? v : 0;
    }

    struct Candidate {
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t offset = 0;
        uint64_t length = 0;
        uint16_t orientation = 0;
        uint64_t area() const { return static_cast<uint64_t>(width) * height; }
    };

    bool checkIFD(uint64_t ifd, Candidate& best) const {
        uint64_t compression = firstValue(ifd, 259);
        uint64_t offset = 0;
        uint64_t length = 0;
        uint32_t width = static_cast<uint32_t>(firstValue(ifd, 256));
        uint32_t height = static_cast<uint32_t>(firstValue(ifd, 257));

        if (compression == 7 || compression == 6) {
            if (width < 128 || height < 128)
                return false;

            Tag offTag = findTag(ifd, 273);
            Tag lenTag = findTag(ifd, 279);
            uint64_t offVal = 0, lenVal = 0;
            size_t offCnt = (offTag.count == 1) ? readValues(offTag, &offVal, 1) : 0;
            size_t lenCnt = (lenTag.count == 1) ? readValues(lenTag, &lenVal, 1) : 0;

            if (offCnt != 1 || lenCnt != 1) {
                offTag = findTag(ifd, 324);
                lenTag = findTag(ifd, 325);
                offCnt = (offTag.count == 1) ? readValues(offTag, &offVal, 1) : 0;
                lenCnt = (lenTag.count == 1) ? readValues(lenTag, &lenVal, 1) : 0;
            }
            if (offCnt == 1 && lenCnt == 1) {
                offset = offVal;
                length = lenVal;
            } else {
                offset = firstValue(ifd, 513);
                length = firstValue(ifd, 514);
            }
        } else {
            offset = firstValue(ifd, 513);
            length = firstValue(ifd, 514);
            if (offset == 0 || length == 0)
                return false;
            if (width == 0) width = 512;
            if (height == 0) height = 512;
        }

        if (length < 4 || length > 150000000)
            return false;
        if (offset > m_fileSize || length > m_fileSize - offset)
            return false;

        uint64_t area = static_cast<uint64_t>(width) * height;
        if (area <= best.area())
            return false;

        uint8_t soi[3];
        if (!readAt(offset, soi, 3)) return false;
        if (soi[0] != 0xFF || soi[1] != 0xD8 || soi[2] != 0xFF)
            return false;

        if (firstValue(ifd, 262) == 32803)
            return false;

        size_t probeLen = (length < 16384) ? static_cast<size_t>(length) : 16384;
        ByteBuffer probe;
        if (!probe.resize(probeLen) || !readAt(offset, probe.data, probeLen))
            return false;

        size_t pos = 2;
        bool isLosslessRaw = false;
        while (pos + 4 < probeLen) {
            if (probe.data[pos] != 0xFF) { ++pos; continue; }
            while (pos < probeLen && probe.data[pos] == 0xFF) ++pos;
            if (pos >= probeLen) break;
            uint8_t marker = probe.data[pos++];
            if (marker == 0xD8 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7) || marker == 0x01)
                continue;
            if (marker == 0xC3 || marker == 0xC7 || marker == 0xCB || marker == 0xCF) {
                isLosslessRaw = true;
                break;
            }
            if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2 || marker == 0xDA)
                break;
            if (pos + 2 > probeLen) break;
            uint16_t segLen = static_cast<uint16_t>((probe.data[pos] << 8) | probe.data[pos + 1]);
            if (segLen < 2) break;
            pos += segLen;
        }
        if (isLosslessRaw)
            return false;

        best.width = width;
        best.height = height;
        best.offset = offset;
        best.length = length;
        uint64_t orient = firstValue(ifd, 274);
        if (orient >= 1 && orient <= 8)
            best.orientation = static_cast<uint16_t>(orient);
        return true;
    }

    Candidate findBestCandidate(uint16_t& outRootOrientation) const {
        Candidate best;
        outRootOrientation = 1;
        if (!m_headerValid) return best;

        uint64_t rootIFD = 0;
        if (m_bigTiff) {
            if (!read64(8, rootIFD)) return best;
        } else {
            uint32_t r32 = 0;
            if (!read32(4, r32)) return best;
            rootIFD = r32;
        }

        uint64_t rootOrient = firstValue(rootIFD, 274);
        outRootOrientation = (rootOrient >= 1 && rootOrient <= 8) ? static_cast<uint16_t>(rootOrient) : 1;

        uint64_t queue[64];
        size_t qSize = 0;
        uint64_t visited[64];
        size_t vSize = 0;

        queue[qSize++] = rootIFD;

        while (qSize > 0 && vSize < 64) {
            uint64_t ifd = queue[--qSize];
            if (ifd == 0 || ifd >= m_fileSize)
                continue;

            bool seen = false;
            for (size_t i = 0; i < vSize; ++i) {
                if (visited[i] == ifd) { seen = true; break; }
            }
            if (seen) continue;
            visited[vSize++] = ifd;

            checkIFD(ifd, best);

            uint64_t subIFDs[32];
            size_t subCnt = readValues(findTag(ifd, 330), subIFDs, 32);
            for (size_t i = 0; i < subCnt && qSize < 64; ++i)
                queue[qSize++] = subIFDs[i];

            uint64_t count = 0;
            bool okCount = false;
            if (m_bigTiff) {
                okCount = read64(ifd, count);
            } else {
                uint16_t c16 = 0;
                okCount = read16(ifd, c16);
                count = c16;
            }
            if (okCount && count <= 4096) {
                uint64_t nextPos = ifd + (m_bigTiff ? 8 : 2) + count * (m_bigTiff ? 20 : 12);
                uint64_t nextSize = m_bigTiff ? 8 : 4;
                if (nextPos + nextSize <= m_fileSize && qSize < 64) {
                    uint64_t next = 0;
                    if (m_bigTiff) {
                        if (read64(nextPos, next) && next) queue[qSize++] = next;
                    } else {
                        uint32_t n32 = 0;
                        if (read32(nextPos, n32) && n32) queue[qSize++] = n32;
                    }
                }
            }
        }
        return best;
    }

public:
    DNGParser(ReadCallback fn, void* ctx, uint64_t size)
        : m_readFn(fn), m_ctx(ctx), m_fileSize(size) {
        if (m_fileSize < 16) return;

        uint8_t header[2];
        if (!readAt(0, header, 2)) return;
        if (header[0] == 'I' && header[1] == 'I')
            m_littleEndian = true;
        else if (header[0] == 'M' && header[1] == 'M')
            m_littleEndian = false;
        else
            return;

        uint16_t magic = 0;
        if (!read16(2, magic)) return;
        if (magic == 42) {
            m_bigTiff = false;
            m_headerValid = true;
        } else if (magic == 43) {
            uint16_t s1 = 0, s2 = 0;
            if (read16(4, s1) && read16(6, s2) && s1 == 8 && s2 == 0) {
                m_bigTiff = true;
                m_headerValid = true;
            }
        }
    }

    bool isValid() const { return m_headerValid; }

    bool hasValidPreview(uint32_t minWidth = 256, uint32_t minHeight = 256) const {
        if (!m_headerValid) return false;
        uint16_t orient = 1;
        Candidate best = findBestCandidate(orient);
        return best.area() > 0 && best.width >= minWidth && best.height >= minHeight;
    }

    DNGPreview extractBestPreview(uint32_t minWidth = 256, uint32_t minHeight = 256) const {
        DNGPreview result;
        if (!m_headerValid) return result;

        uint16_t rootOrient = 1;
        Candidate best = findBestCandidate(rootOrient);
        if (best.area() == 0 || best.width < minWidth || best.height < minHeight)
            return result;

        size_t len = static_cast<size_t>(best.length);
        if (!result.jpegData.resize(len))
            return result;
        if (!readAt(best.offset, result.jpegData.data, len)) {
            result.jpegData.clear();
            return result;
        }

        size_t end = result.jpegData.size;
        while (end > 2 && result.jpegData.data[end - 1] == 0)
            --end;

        if (end < 4 || result.jpegData.data[0] != 0xFF || result.jpegData.data[1] != 0xD8) {
            result.jpegData.clear();
            return result;
        }

        result.jpegData.shrink(end);
        result.width = best.width;
        result.height = best.height;
        uint16_t subOrient = (best.orientation >= 1 && best.orientation <= 8) ? best.orientation : 1;
        result.orientation = (rootOrient > 1 && rootOrient <= 8) ? rootOrient : subOrient;
        result.valid = true;
        return result;
    }
};
