// 64-bit words, for C++ and Vulkan. WebGL2's own: src/gl/numbers.glsl.
SHARED uint64_t Wide(int i) { return uint64_t(i); }   // its sign kept
SHARED uint64_t Plus(uint64_t word, int n) { return word + uint64_t(n); }
const uint64_t kZero64 = uint64_t(0);
SHARED uint64_t Mix64(uint64_t x) {
    uint64_t z = x + 0x9e3779b97f4a7c15UL;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9UL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebUL;
    return z ^ (z >> 31);
}
// A draw, 0..1: the first 24 bits, all a float holds.
SHARED float Unit(uint64_t h) { return float(uint(h >> 40)) * (1.0f / 16777216.0f); }
// The stream of draws of a thing by its number.
SHARED uint64_t StreamOf(uint number) { return (uint64_t(number) + uint64_t(1)) * 0x9e3779b97f4a7c15UL; }
// Sums of whole numbers: the same in any order.
const int64_t kNoSum = int64_t(0);
SHARED int64_t Added(int64_t sum, int n) { return sum + int64_t(n); }
SHARED int64_t AddedLong(int64_t sum, float n) { return sum + int64_t(n); }   // (its odd part left out)
SHARED bool Some(int64_t sum) { return sum > int64_t(0); }
