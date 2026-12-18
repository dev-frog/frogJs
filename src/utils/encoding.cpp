#include "frogjs/encoding.h"
#include "frogjs/buffer.h"
#include "frogjs/v8_compat.h"
#include <algorithm>
#include <cctype>
#include <memory>
#include <vector>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

using namespace v8;

namespace frogjs {

namespace {

const char kHexDigits[] = "0123456789abcdef";
const char kBase64Chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
const char kBase64UrlChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

// Value of each byte as a hex digit and as a base64 character (both alphabets:
// '+' and '-' are 62, '/' and '_' are 63), or -1
struct DecodeTables {
    int8_t hex[256];
    int8_t base64[256];
    constexpr DecodeTables() : hex(), base64() {
        for (int c = 0; c < 256; c++) {
            hex[c] = -1;
            base64[c] = -1;
            if (c >= '0' && c <= '9') hex[c] = static_cast<int8_t>(c - '0');
            if (c >= 'a' && c <= 'f') hex[c] = static_cast<int8_t>(c - 'a' + 10);
            if (c >= 'A' && c <= 'F') hex[c] = static_cast<int8_t>(c - 'A' + 10);
            if (c >= 'A' && c <= 'Z') base64[c] = static_cast<int8_t>(c - 'A');
            if (c >= 'a' && c <= 'z') base64[c] = static_cast<int8_t>(c - 'a' + 26);
            if (c >= '0' && c <= '9') base64[c] = static_cast<int8_t>(c - '0' + 52);
        }
        base64[static_cast<int>('+')] = base64[static_cast<int>('-')] = 62;
        base64[static_cast<int>('/')] = base64[static_cast<int>('_')] = 63;
    }
};
constexpr DecodeTables kTables;

inline int HexValue(uint16_t c) {
    return c < 256 ? kTables.hex[c] : -1;
}

inline int Base64Value(uint16_t c) {
    return c < 256 ? kTables.base64[c] : -1;
}

std::vector<uint16_t> CodeUnits(Isolate* isolate, Local<String> str) {
    std::vector<uint16_t> units(str->Length());
    if (!units.empty()) WriteTwoByte(isolate, str, units.data());
    return units;
}

// SIMD versions of the four conversions, for arm64. Each does as many whole
// blocks as it can; the portable loops after them do the rest (and everything,
// on other machines).
#if defined(__aarch64__)

// Returns the bytes encoded, a multiple of 16
size_t HexEncodeBlocks(const uint8_t* data, size_t length, uint8_t* out) {
    const uint8x16_t digits = vld1q_u8(reinterpret_cast<const uint8_t*>(kHexDigits));
    size_t i = 0;
    for (; i + 16 <= length; i += 16) {
        uint8x16_t bytes = vld1q_u8(data + i);
        uint8x16x2_t pairs = {{vqtbl1q_u8(digits, vshrq_n_u8(bytes, 4)), vqtbl1q_u8(digits, vandq_u8(bytes, vdupq_n_u8(15)))}};
        vst2q_u8(out + i * 2, pairs);
    }
    return i;
}

// The value of each hex digit; *valid loses the lanes that aren't one
inline uint8x16_t HexValues(uint8x16_t chars, uint8x16_t* valid) {
    uint8x16_t digit = vsubq_u8(chars, vdupq_n_u8('0'));
    uint8x16_t letter = vsubq_u8(vorrq_u8(chars, vdupq_n_u8(0x20)), vdupq_n_u8('a'));
    uint8x16_t is_digit = vcltq_u8(digit, vdupq_n_u8(10));
    uint8x16_t is_letter = vcltq_u8(letter, vdupq_n_u8(6));
    *valid = vandq_u8(*valid, vorrq_u8(is_digit, is_letter));
    return vbslq_u8(is_digit, digit, vaddq_u8(letter, vdupq_n_u8(10)));
}

// Returns the characters decoded, a multiple of 32: stops before a block with
// anything but hex digits
size_t HexDecodeBlocks(const uint8_t* chars, size_t length, uint8_t* out) {
    size_t i = 0;
    for (; i + 32 <= length; i += 32) {
        uint8x16x2_t pairs = vld2q_u8(chars + i);
        uint8x16_t valid = vdupq_n_u8(0xFF);
        uint8x16_t high = HexValues(pairs.val[0], &valid);
        uint8x16_t low = HexValues(pairs.val[1], &valid);
        if (vminvq_u8(valid) == 0) break;
        vst1q_u8(out + i / 2, vorrq_u8(vshlq_n_u8(high, 4), low));
    }
    return i;
}

// Returns the bytes encoded, a multiple of 48
size_t Base64EncodeBlocks(const uint8_t* data, size_t length, const char* alphabet, uint8_t* out) {
    const uint8x16x4_t table = vld1q_u8_x4(reinterpret_cast<const uint8_t*>(alphabet));
    const uint8x16_t mask = vdupq_n_u8(63);
    size_t i = 0;
    for (; i + 48 <= length; i += 48, out += 64) {
        uint8x16x3_t in = vld3q_u8(data + i);
        uint8x16x4_t chars;
        chars.val[0] = vqtbl4q_u8(table, vshrq_n_u8(in.val[0], 2));
        chars.val[1] = vqtbl4q_u8(table, vandq_u8(vorrq_u8(vshlq_n_u8(in.val[0], 4), vshrq_n_u8(in.val[1], 4)), mask));
        chars.val[2] = vqtbl4q_u8(table, vandq_u8(vorrq_u8(vshlq_n_u8(in.val[1], 2), vshrq_n_u8(in.val[2], 6)), mask));
        chars.val[3] = vqtbl4q_u8(table, vandq_u8(in.val[2], mask));
        vst4q_u8(out, chars);
    }
    return i;
}

// Returns the characters decoded, a multiple of 64: stops before a block with
// anything outside the alphabets ('=' and line breaks too)
size_t Base64DecodeBlocks(const uint8_t* chars, size_t length, uint8_t* out) {
    const uint8_t* values = reinterpret_cast<const uint8_t*>(kTables.base64);
    const uint8x16x4_t low_table = vld1q_u8_x4(values);
    const uint8x16x4_t high_table = vld1q_u8_x4(values + 64);
    size_t i = 0;
    for (; i + 64 <= length; i += 64, out += 48) {
        uint8x16x4_t in = vld4q_u8(chars + i);
        uint8x16_t bad = vdupq_n_u8(0);
        for (uint8x16_t& lane : in.val) {
            // Characters 0-63 from one table and 64-127 from the other. Invalid
            // ones are 0xFF there, and those above 127 have their own high bit.
            uint8x16_t value = vqtbl4q_u8(low_table, lane);
            value = vqtbx4q_u8(value, high_table, veorq_u8(lane, vdupq_n_u8(64)));
            bad = vorrq_u8(bad, vorrq_u8(value, lane));
            lane = value;
        }
        if (vmaxvq_u8(bad) >= 0x80) break;
        uint8x16x3_t bytes;
        bytes.val[0] = vorrq_u8(vshlq_n_u8(in.val[0], 2), vshrq_n_u8(in.val[1], 4));
        bytes.val[1] = vorrq_u8(vshlq_n_u8(in.val[1], 4), vshrq_n_u8(in.val[2], 2));
        bytes.val[2] = vorrq_u8(vshlq_n_u8(in.val[2], 6), in.val[3]);
        vst3q_u8(out, bytes);
    }
    return i;
}

#else

size_t HexEncodeBlocks(const uint8_t*, size_t, uint8_t*) { return 0; }
size_t HexDecodeBlocks(const uint8_t*, size_t, uint8_t*) { return 0; }
size_t Base64EncodeBlocks(const uint8_t*, size_t, const char*, uint8_t*) { return 0; }
size_t Base64DecodeBlocks(const uint8_t*, size_t, uint8_t*) { return 0; }

#endif

// Two-byte strings are rare here: only the portable loops read them
size_t HexDecodeBlocks(const uint16_t*, size_t, uint8_t*) { return 0; }
size_t Base64DecodeBlocks(const uint16_t*, size_t, uint8_t*) { return 0; }

// Scratch space that starts on the stack and isn't zeroed first
class Scratch {
public:
    explicit Scratch(size_t size) {
        if (size > sizeof(small_)) large_ = std::make_unique_for_overwrite<uint8_t[]>(size);
    }
    uint8_t* data() { return large_ ? large_.get() : small_; }

private:
    uint8_t small_[4096];
    std::unique_ptr<uint8_t[]> large_;
};

void HexEncode(const uint8_t* data, size_t length, uint8_t* out) {
    for (size_t i = HexEncodeBlocks(data, length, out); i < length; i++) {
        out[i * 2] = static_cast<uint8_t>(kHexDigits[data[i] >> 4]);
        out[i * 2 + 1] = static_cast<uint8_t>(kHexDigits[data[i] & 0x0F]);
    }
}

// out must hold (length + 2) / 3 * 4 bytes. Returns the characters written.
size_t Base64Encode(const uint8_t* data, size_t length, bool url, uint8_t* out) {
    const char* chars = url ? kBase64UrlChars : kBase64Chars;
    size_t i = Base64EncodeBlocks(data, length, chars, out);
    size_t written = i / 3 * 4;
    for (; i + 2 < length; i += 3) {
        uint32_t n = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
        out[written++] = static_cast<uint8_t>(chars[(n >> 18) & 63]);
        out[written++] = static_cast<uint8_t>(chars[(n >> 12) & 63]);
        out[written++] = static_cast<uint8_t>(chars[(n >> 6) & 63]);
        out[written++] = static_cast<uint8_t>(chars[n & 63]);
    }
    size_t rest = length - i;
    if (rest > 0) {
        uint32_t n = data[i] << 16;
        if (rest == 2) n |= data[i + 1] << 8;
        out[written++] = static_cast<uint8_t>(chars[(n >> 18) & 63]);
        out[written++] = static_cast<uint8_t>(chars[(n >> 12) & 63]);
        if (rest == 2) out[written++] = static_cast<uint8_t>(chars[(n >> 6) & 63]);
        if (!url) {
            out[written++] = '=';
            if (rest == 1) out[written++] = '=';
        }
    }
    return written;
}

}  // namespace

bool ParseEncoding(const std::string& name, Encoding* encoding) {
    std::string lower(name);
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "utf8" || lower == "utf-8") *encoding = Encoding::kUtf8;
    else if (lower == "hex") *encoding = Encoding::kHex;
    else if (lower == "base64") *encoding = Encoding::kBase64;
    else if (lower == "base64url") *encoding = Encoding::kBase64Url;
    else if (lower == "latin1" || lower == "binary") *encoding = Encoding::kLatin1;
    else if (lower == "ascii") *encoding = Encoding::kAscii;
    else if (lower == "utf16le" || lower == "utf-16le" || lower == "ucs2" || lower == "ucs-2") *encoding = Encoding::kUtf16le;
    else return false;
    return true;
}

bool GetEncodingArg(Isolate* isolate, Local<Value> value, Encoding fallback, Encoding* encoding) {
    if (value.IsEmpty() || value->IsNullOrUndefined()) {
        *encoding = fallback;
        return true;
    }
    String::Utf8Value name(isolate, value);
    if (*name != nullptr && ParseEncoding(*name, encoding)) return true;

    std::string message = std::string("Unknown encoding: ") + (*name != nullptr ? *name : "");
    Local<Value> error = Exception::TypeError(String::NewFromUtf8(isolate, message.c_str()).ToLocalChecked());
    Local<Context> context = isolate->GetCurrentContext();
    error.As<Object>()->Set(context, String::NewFromUtf8Literal(isolate, "code"),
        String::NewFromUtf8Literal(isolate, "ERR_UNKNOWN_ENCODING")).Check();
    isolate->ThrowException(error);
    return false;
}

namespace {

// One-byte strings (almost all of them) are read without widening. out must
// hold MaxDecodedLength() bytes. Returns the bytes written.
template <typename Unit>
size_t DecodeHex(const Unit* units, size_t length, char* out) {
    size_t i = HexDecodeBlocks(units, length, reinterpret_cast<uint8_t*>(out));
    size_t written = i / 2;
    for (; i + 1 < length; i += 2) {
        int high = HexValue(units[i]);
        int low = HexValue(units[i + 1]);
        if (high < 0 || low < 0) break;
        out[written++] = static_cast<char>((high << 4) | low);
    }
    return written;
}

template <typename Unit>
size_t DecodeBase64(const Unit* units, size_t length, char* out) {
    size_t written = 0;
    uint32_t bits = 0;
    int count = 0;
    size_t next_blocks = 0;  // where to try whole blocks again, after one that had other characters
    for (size_t i = 0; i < length; i++) {
        if (count == 0 && i >= next_blocks) {
            size_t done = Base64DecodeBlocks(units + i, length - i, reinterpret_cast<uint8_t*>(out) + written);
            i += done;
            written += done / 4 * 3;
            next_blocks = i + 64;
            if (i == length) break;
        }
        if (units[i] == '=') break;
        int value = Base64Value(units[i]);
        if (value < 0) continue;
        bits = (bits << 6) | static_cast<uint32_t>(value);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out[written++] = static_cast<char>((bits >> count) & 0xFF);
        }
    }
    return written;
}

}  // namespace

std::string DecodeString(Isolate* isolate, Local<String> str, Encoding encoding) {
    std::string out;
    size_t length = str->Length();
    switch (encoding) {
        case Encoding::kUtf8: {
            out.resize(Utf8Length(isolate, str));
            if (!out.empty()) WriteUtf8(isolate, str, &out[0], out.size());
            break;
        }
        case Encoding::kLatin1:
        case Encoding::kAscii:
            // Code units above 255 keep their low byte
            out.resize(length);
            if (length > 0) WriteOneByte(isolate, str, reinterpret_cast<uint8_t*>(&out[0]));
            break;
        case Encoding::kHex:
        case Encoding::kBase64:
        case Encoding::kBase64Url:
            out.resize(MaxDecodedLength(length, encoding));
            out.resize(DecodeInto(isolate, str, encoding, out.empty() ? nullptr : &out[0]));
            break;
        case Encoding::kUtf16le: {
            // Each UTF-16 code unit, lone surrogates included, little-endian
            std::vector<uint16_t> units = CodeUnits(isolate, str);
            out.resize(units.size() * 2);
            for (size_t i = 0; i < units.size(); i++) {
                out[i * 2] = static_cast<char>(units[i] & 0xFF);
                out[i * 2 + 1] = static_cast<char>(units[i] >> 8);
            }
            break;
        }
    }
    return out;
}

size_t MaxDecodedLength(size_t string_length, Encoding encoding) {
    if (encoding == Encoding::kHex) return string_length / 2;
    return string_length / 4 * 3 + 3;
}

size_t DecodeInto(Isolate* isolate, Local<String> str, Encoding encoding, char* out) {
    size_t length = str->Length();
    if (length == 0) return 0;
    if (str->IsOneByte()) {
        Scratch scratch(length);
        uint8_t* units = scratch.data();
        WriteOneByte(isolate, str, units);
        return encoding == Encoding::kHex ? DecodeHex(units, length, out) : DecodeBase64(units, length, out);
    }
    std::vector<uint16_t> units = CodeUnits(isolate, str);
    return encoding == Encoding::kHex ? DecodeHex(units.data(), length, out) : DecodeBase64(units.data(), length, out);
}

// Strings have a maximum length; going past it must throw, not abort
static Local<String> ThrowStringTooLong(Isolate* isolate) {
    Local<Value> error = Exception::Error(String::NewFromUtf8Literal(isolate,
        "Cannot create a string longer than the maximum string length"));
    error.As<Object>()->Set(isolate->GetCurrentContext(), String::NewFromUtf8Literal(isolate, "code"),
        String::NewFromUtf8Literal(isolate, "ERR_STRING_TOO_LONG")).Check();
    isolate->ThrowException(error);
    return Local<String>();
}

MaybeLocal<String> EncodeBytes(Isolate* isolate, const char* data, size_t length, Encoding encoding) {
    const size_t max = static_cast<size_t>(String::kMaxLength);
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(data);
    if (length > max * 3) return ThrowStringTooLong(isolate);

    Local<String> result;
    switch (encoding) {
        case Encoding::kUtf8:
            if (String::NewFromUtf8(isolate, data, NewStringType::kNormal, static_cast<int>(length)).ToLocal(&result)) {
                return result;
            }
            return ThrowStringTooLong(isolate);
        case Encoding::kLatin1:
            if (length <= max && String::NewFromOneByte(isolate, bytes, NewStringType::kNormal,
                    static_cast<int>(length)).ToLocal(&result)) {
                return result;
            }
            return ThrowStringTooLong(isolate);
        case Encoding::kAscii: {
            if (length > max) return ThrowStringTooLong(isolate);
            std::vector<uint8_t> masked(bytes, bytes + length);
            for (uint8_t& byte : masked) byte &= 0x7F;
            if (String::NewFromOneByte(isolate, masked.data(), NewStringType::kNormal,
                    static_cast<int>(length)).ToLocal(&result)) {
                return result;
            }
            return ThrowStringTooLong(isolate);
        }
        case Encoding::kHex: {
            if (length > max / 2) return ThrowStringTooLong(isolate);
            Scratch out(length * 2);
            HexEncode(bytes, length, out.data());
            if (String::NewFromOneByte(isolate, out.data(), NewStringType::kNormal,
                    static_cast<int>(length * 2)).ToLocal(&result)) {
                return result;
            }
            return ThrowStringTooLong(isolate);
        }
        case Encoding::kBase64:
        case Encoding::kBase64Url: {
            if (length > max / 4 * 3) return ThrowStringTooLong(isolate);
            Scratch out((length + 2) / 3 * 4);
            size_t written = Base64Encode(bytes, length, encoding == Encoding::kBase64Url, out.data());
            if (String::NewFromOneByte(isolate, out.data(), NewStringType::kNormal,
                    static_cast<int>(written)).ToLocal(&result)) {
                return result;
            }
            return ThrowStringTooLong(isolate);
        }
        case Encoding::kUtf16le: {
            // Pairs of bytes; an odd last byte is dropped, as in Node.js
            size_t units_length = length / 2;
            if (units_length > max) return ThrowStringTooLong(isolate);
            std::vector<uint16_t> units(units_length);
            for (size_t i = 0; i < units_length; i++) {
                units[i] = static_cast<uint16_t>(bytes[i * 2] | (bytes[i * 2 + 1] << 8));
            }
            if (String::NewFromTwoByte(isolate, units.data(), NewStringType::kNormal, static_cast<int>(units_length)).ToLocal(&result)) {
                return result;
            }
            return ThrowStringTooLong(isolate);
        }
    }
    return ThrowStringTooLong(isolate);
}

bool GetBinaryData(Local<Value> value, std::string* out) {
    if (value->IsArrayBufferView()) {
        Local<ArrayBufferView> view = value.As<ArrayBufferView>();
        out->resize(view->ByteLength());
        if (!out->empty()) view->CopyContents(&(*out)[0], out->size());
        return true;
    }
    if (value->IsArrayBuffer()) {
        std::shared_ptr<BackingStore> store = value.As<ArrayBuffer>()->GetBackingStore();
        out->assign(static_cast<const char*>(store->Data()), store->ByteLength());
        return true;
    }
    return false;
}

}  // namespace frogjs
