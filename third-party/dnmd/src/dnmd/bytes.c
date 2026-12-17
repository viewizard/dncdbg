#include "internal.h"

uint32_t align_to(uint32_t val, uint32_t align)
{
    assert(align != 0);
    return (val + (align - 1)) & ~(align - 1);
}

// Brian Kernighan's algorithm for counting bits
size_t count_set_bits(uint64_t val)
{
    size_t count = 0;
    while (val)
    {
        val = val & (val - 1);
        count++;
    }
    return count;
}

bool advance_stream(uint8_t const** data, size_t* data_len, size_t b)
{
    assert(data != NULL && data_len != NULL);
    if (*data_len < b)
        return false;

    *data += b;
    *data_len -= b;
    return true;
}

bool advance_output_stream(uint8_t** data, size_t* data_len, size_t b)
{
    assert(data != NULL && data_len != NULL);
    if (*data_len < b)
        return false;

    *data += b;
    *data_len -= b;
    return true;
}

// This is a little-endian format in the physical form.
static bool read_le(uint8_t const** data, size_t* data_len, void* o, size_t o_size)
{
    assert(data != NULL && data_len != NULL && o != NULL);
    if (*data_len < o_size)
        return false;

    uint64_t integer;
    uint8_t const* d = *data;
    switch (o_size)
    {
    case 8:
        integer = (uint64_t)*d++;
        integer |= (uint64_t)*d++ << 8;
        integer |= (uint64_t)*d++ << 16;
        integer |= (uint64_t)*d++ << 24;
        integer |= (uint64_t)*d++ << 32;
        integer |= (uint64_t)*d++ << 40;
        integer |= (uint64_t)*d++ << 48;
        integer |= (uint64_t)*d++ << 56;
        break;
    case 4:
        integer = (uint64_t)*d++;
        integer |= (uint64_t)*d++ << 8;
        integer |= (uint64_t)*d++ << 16;
        integer |= (uint64_t)*d++ << 24;
        break;
    case 2:
        integer = (uint64_t)*d++;
        integer |= (uint64_t)*d++ << 8;
        break;
    case 1:
        integer = (uint64_t)*d++;
        break;
    default:
        return false;
    }

    memcpy(o, &integer, o_size);
    *data = d;
    *data_len -= o_size;
    return true;
}

bool read_u8(uint8_t const** data, size_t* data_len, uint8_t* o)
{
    return read_le(data, data_len, o, sizeof(*o));
}

// MSVC doesn't optimize away the implementation on Little-Endian platforms,
// so manually provide an optimized implementation for MSVC.
#ifndef _MSC_VER
bool read_u16(uint8_t const** data, size_t* data_len, uint16_t* o)
{
    return read_le(data, data_len, o, sizeof(*o));
}

bool read_u32(uint8_t const** data, size_t* data_len, uint32_t* o)
{
    return read_le(data, data_len, o, sizeof(*o));
}

bool read_u64(uint8_t const** data, size_t* data_len, uint64_t* o)
{
    return read_le(data, data_len, o, sizeof(*o));
}

#else
bool read_u16(uint8_t const** data, size_t* data_len, uint16_t* o)
{
    if (*data_len < sizeof(*o))
        return false;

    memcpy(o, *data, sizeof(*o));
    *data += sizeof(*o);
    *data_len -= sizeof(*o);
    return true;
}

bool read_u32(uint8_t const** data, size_t* data_len, uint32_t* o)
{
    if (*data_len < sizeof(*o))
        return false;

    memcpy(o, *data, sizeof(*o));
    *data += sizeof(*o);
    *data_len -= sizeof(*o);
    return true;
}

bool read_u64(uint8_t const** data, size_t* data_len, uint64_t* o)
{
    if (*data_len < sizeof(*o))
        return false;

    memcpy(o, *data, sizeof(*o));
    *data += sizeof(*o);
    *data_len -= sizeof(*o);
    return true;
}

#endif

bool write_u8(uint8_t** data, size_t* data_len, uint8_t o)
{
    assert(data != NULL && data_len != NULL);
    if (*data_len < 1)
        return false;

    **data = o;
    ++(*data);
    --(*data_len);
    return true;
}

// II.23.2
// This is a big-endian format in the physical form.
bool decompress_u32(uint8_t const** data, size_t* data_len, uint32_t* o)
{
    assert(data != NULL && data_len != NULL && o != NULL);
    if (*data_len == 0)
        return false;

    uint8_t const* s = *data;
    assert(s != NULL);

    uint32_t val;

    // The valid leading bits are 00, 10, and 110.
    // All others are invalid.
    // PERF: Check for 00 vs 10 first as we get better codegen
    // on Intel/AMD processors (shorter instruction sequences and better branch prediction).
    if ((*s & 0x80) == 0x00)
    {
        if (*data_len < 1)
            return false;

        *data_len -= 1;
        val = *s++;
    }
    else if ((*s & 0xC0) == 0x80)
    {
        if (*data_len < 2)
            return false;

        *data_len -= 2;
        val = ((*s++ & 0x3f) << 8);
        val |= *s++;
    }
    else if ((*s & 0xE0) == 0xC0)
    {
        if (*data_len < 4)
            return false;

        *data_len -= 4;
        val = ((*s++ & 0x1f) << 24);
        val |= (*s++ << 16);
        val |= (*s++ << 8);
        val |= *s++;
    }
    else
    {
        return false;
    }

    *o = val;
    *data = s;
    return true;
}

enum {
    SIGN_MASK_ONEBYTE  = 0xffffffc0,        // Mask the same size as the missing bits.
    SIGN_MASK_TWOBYTE  = 0xffffe000,        // Mask the same size as the missing bits.
    SIGN_MASK_FOURBYTE = 0xf0000000,        // Mask the same size as the missing bits.
};

// II.23.2
// This is a big-endian format in the physical form.
bool decompress_i32(uint8_t const** data, size_t* data_len, int32_t* o)
{
    assert(data != NULL && data_len != NULL && o != NULL);

    uint32_t unsigned_value;
    size_t original_data_len = *data_len;
    if (!decompress_u32(data, data_len, &unsigned_value))
        return false;

    bool is_signed = (unsigned_value & 1) != 0;
    unsigned_value >>= 1;
    if (is_signed)
    {
        switch (original_data_len - *data_len)
        {
            // Sign extend the value based on the number of bytes used.
            case 1:
                unsigned_value |= SIGN_MASK_ONEBYTE;
                break;
            case 2:
                unsigned_value |= SIGN_MASK_TWOBYTE;
                break;
            case 4:
                unsigned_value |= SIGN_MASK_FOURBYTE;
                break;
            default:
                assert(false);
                return false;
        }
    }
    *o = (int32_t)unsigned_value;
    return true;
}
