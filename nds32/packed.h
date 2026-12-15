/* Raw DEFLATE (RFC 1951) for the builder's geometry and score streams.
 * Decodes into the final RAM buffer, using it as the back-reference window.
 * Only the builder produces these streams. The IWAD contains no compressed
 * stream passed directly to this decoder. */
typedef struct {
    const uint8_t *next;
    unsigned value, available;
} BitStream;

typedef struct {
    uint16_t count[16], symbols[288];
} Huffman;

static unsigned take_bits(BitStream *s, unsigned n)
{
    while (s->available < n) {
        s->value |= (unsigned)*s->next++ << s->available;
        s->available += 8;
    }
    unsigned value = s->value & ((1u << n) - 1);
    s->value >>= n;
    s->available -= n;
    return value;
}

static void build_tree(Huffman *tree, const uint8_t *length, unsigned n)
{
    unsigned next[16], first = 0;
    for (unsigned i = 0; i < 16; i++) tree->count[i] = 0;
    for (unsigned i = 0; i < n; i++) tree->count[length[i]]++;
    for (unsigned i = 1; i < 16; i++) {
        next[i] = first;
        first += tree->count[i];
    }
    for (unsigned i = 0; i < n; i++)
        if (length[i]) tree->symbols[next[length[i]]++] = i;
}

static unsigned symbol(BitStream *s, const Huffman *tree)
{
    unsigned code = 0, first = 0;
    for (unsigned i = 1; i < 16; i++) {
        code = code * 2 + take_bits(s, 1);
        unsigned n = tree->count[i];
        if (code < n) return tree->symbols[first + code];
        first += n;
        code -= n;
    }
    return 0;
}

void inflate_asset(uint8_t *out, const uint8_t *source)
{
    BitStream s = {source, 0, 0};
    /* Boot, map and score loads are serialized on the main thread.
     * Keep the shared decoder workspace off the 4 KiB panel stack. */
    static Huffman literals, distances;
    static uint8_t lengths[320];
    unsigned final;
    do {
        final = take_bits(&s, 1);
        unsigned type = take_bits(&s, 2);
        if (type == 0) {
            s.value = s.available = 0;
            unsigned bytes = take_bits(&s, 16);
            s.next += 2;  /* Complement of the length. */
            while (bytes--) *out++ = *s.next++;
            continue;
        }
        unsigned nl = 288, nd = 32;
        if (type == 1) {
            for (unsigned i = 0; i < 320; i++)
                lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : i < 288 ? 8 : 5;
        } else {
            static const uint8_t order[] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
            nl = 257 + take_bits(&s, 5);
            nd = 1 + take_bits(&s, 5);
            unsigned count = 4 + take_bits(&s, 4);
            for (unsigned i = 0; i < 19; i++)
                lengths[order[i]] = i < count ? take_bits(&s, 3) : 0;
            build_tree(&literals, lengths, 19);
            for (unsigned i = 0; i < nl + nd;) {
                unsigned c = symbol(&s, &literals);
                if (c < 16) lengths[i++] = c;
                else {
                    unsigned value = c == 16 ? lengths[i - 1] : 0;
                    unsigned run = (c == 18 ? 11 : 3) + take_bits(&s, c == 16 ? 2 : c == 17 ? 3 : 7);
                    while (run--) lengths[i++] = value;
                }
            }
        }
        build_tree(&literals, lengths, nl);
        build_tree(&distances, lengths + nl, nd);
        for (;;) {
            unsigned c = symbol(&s, &literals);
            if (c < 256) { *out++ = c; continue; }
            if (c == 256) break;
            c -= 257;
            unsigned len = c + 3;
            if (c == 28) len = 258;
            else if (c >= 8) {
                unsigned extra = (c >> 2) - 1;
                len = 3 + ((4 + (c & 3)) << extra) + take_bits(&s, extra);
            }
            c = symbol(&s, &distances);
            unsigned dist = c + 1;
            if (c >= 4) {
                unsigned extra = (c >> 1) - 1;
                dist = 1 + ((2 + (c & 1)) << extra) + take_bits(&s, extra);
            }
            const uint8_t *from = out - dist;
            while (len--) *out++ = *from++;
        }
    } while (!final);
}
