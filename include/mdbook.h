#ifndef MDBOOK_H
#define MDBOOK_H

#include <stdint.h>
#include <stddef.h>

// Explicit 32-bit constants for Kotlin binary decoding
typedef uint32_t MDBNodeType;
#define MDB_NODE_ROOT      0
#define MDB_NODE_PARAGRAPH 1
#define MDB_NODE_HEADING   2
#define MDB_NODE_TEXT      3
#define MDB_NODE_CODE      4
#define MDB_NODE_IMAGE     5
#define MDB_NODE_LINK      6

// Strictly 32-byte struct. No compiler padding surprises.
typedef struct {
    MDBNodeType type;      // 4 bytes
    uint32_t text_start;   // 4 bytes
    uint32_t text_len;     // 4 bytes
    uint32_t first_child;  // 4 bytes
    uint32_t next_sibling; // 4 bytes

    // Properties embedded directly
    uint8_t heading_level; // 1 byte
    uint8_t is_remote;     // 1 byte
    uint16_t _padding;     // 2 bytes 
    uint32_t attr_start;   // 4 bytes 
    uint32_t attr_len;     // 4 bytes 
} MDBNode;

// The Arena Allocator state passed across all threads and parsers
typedef struct {
    MDBNode* node_pool;
    uint32_t pool_capacity;
    uint32_t pool_size;
    char* string_buffer;
    size_t buffer_size;
} MDBContext;

// Public Engine API
MDBContext* mdbook_init(size_t initial_node_capacity);
int mdbook_parse(MDBContext* ctx, const char* markdown_text);
void mdbook_free(MDBContext* ctx);
uint8_t* mdbook_export_buffer(const MDBContext* ctx, size_t* out_size);

#endif // MDBOOK_H