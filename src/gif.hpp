// Minimal, dependency-free animated GIF encoder.
// Uses a fixed 6x7x6 colour cube palette (252 colours) + LZW compression.
#pragma once
#include <cstdint>
#include <vector>

namespace gifenc {

// Frame pixels are tightly packed RGB, top-to-bottom.
struct Encoder {
    int w, h;
    std::vector<uint8_t> out;

    Encoder(int width, int height, int delayCs) : w(width), h(height), delay(delayCs) {
        put("GIF89a", 6);
        u16(w); u16(h);
        out.push_back(0xF7);   // global colour table, 8 bits, 256 entries
        out.push_back(0); out.push_back(0);
        for (int i = 0; i < 256; ++i) {
            if (i < 252) {
                int r = i / 42, g = (i / 6) % 7, b = i % 6;
                out.push_back(uint8_t(r * 255 / 5));
                out.push_back(uint8_t(g * 255 / 6));
                out.push_back(uint8_t(b * 255 / 5));
            } else { out.push_back(0); out.push_back(0); out.push_back(0); }
        }
        // Loop forever
        const uint8_t loop[] = {0x21,0xFF,0x0B,'N','E','T','S','C','A','P','E','2','.','0',0x03,0x01,0x00,0x00,0x00};
        out.insert(out.end(), loop, loop + sizeof(loop));
        idx.resize(size_t(w) * h);
    }

    void addFrame(const uint8_t* rgb) {
        // 4x4 ordered dither for smoother gradients
        static const int bayer[16] = {0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const uint8_t* p = rgb + (size_t(y) * w + x) * 3;
                int d = bayer[(y & 3) * 4 + (x & 3)] - 8;
                auto q = [&](int v, int levels) {
                    int s = v + d * 255 / (levels * 16);
                    s = s < 0 ? 0 : (s > 255 ? 255 : s);
                    return (s * (levels - 1) + 127) / 255;
                };
                idx[size_t(y) * w + x] = uint8_t(q(p[0], 6) * 42 + q(p[1], 7) * 6 + q(p[2], 6));
            }
        }
        // Graphic control extension
        const uint8_t gce[] = {0x21,0xF9,0x04,0x00,uint8_t(delay & 0xFF),uint8_t(delay >> 8),0x00,0x00};
        out.insert(out.end(), gce, gce + sizeof(gce));
        // Image descriptor
        out.push_back(0x2C); u16(0); u16(0); u16(w); u16(h); out.push_back(0);
        lzw();
    }

    std::vector<uint8_t>& finish() { out.push_back(0x3B); return out; }

private:
    int delay;
    std::vector<uint8_t> idx;
    std::vector<uint16_t> dict;

    void put(const char* s, int n) { out.insert(out.end(), s, s + n); }
    void u16(int v) { out.push_back(uint8_t(v & 0xFF)); out.push_back(uint8_t((v >> 8) & 0xFF)); }

    void lzw() {
        const int minCode = 8, clear = 256, eoi = 257;
        out.push_back(minCode);
        std::vector<uint8_t> block; block.reserve(255);
        uint32_t bitBuf = 0; int bitCnt = 0;
        auto flushBlock = [&] {
            if (!block.empty()) { out.push_back(uint8_t(block.size())); out.insert(out.end(), block.begin(), block.end()); block.clear(); }
        };
        auto emit = [&](int code, int size) {
            bitBuf |= uint32_t(code) << bitCnt; bitCnt += size;
            while (bitCnt >= 8) {
                block.push_back(uint8_t(bitBuf & 0xFF)); bitBuf >>= 8; bitCnt -= 8;
                if (block.size() == 255) flushBlock();
            }
        };
        dict.assign(4096 * 256, 0);
        int codeSize = minCode + 1, next = eoi + 1;
        emit(clear, codeSize);
        int cur = idx[0];
        for (size_t i = 1; i < idx.size(); ++i) {
            int k = idx[i];
            uint16_t& slot = dict[size_t(cur) * 256 + k];
            if (slot) { cur = slot; continue; }
            emit(cur, codeSize);
            if (next < 4096) {
                slot = uint16_t(next++);
                if (next > (1 << codeSize) && codeSize < 12) ++codeSize;
            } else {
                emit(clear, codeSize);
                dict.assign(4096 * 256, 0);
                codeSize = minCode + 1; next = eoi + 1;
            }
            cur = k;
        }
        emit(cur, codeSize);
        emit(eoi, codeSize);
        if (bitCnt > 0) { block.push_back(uint8_t(bitBuf & 0xFF)); }
        flushBlock();
        out.push_back(0);
    }
};

} // namespace gifenc
