#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../include/mdbook.h"
#include "../include/md4c.h"

// --- Arena Allocator ---
MDBContext* mdbook_init(size_t initial_node_capacity) {
    MDBContext* ctx = (MDBContext*)malloc(sizeof(MDBContext));
    if (!ctx) return NULL;

    ctx->node_pool = (MDBNode*)malloc(sizeof(MDBNode) * initial_node_capacity);
    ctx->pool_capacity = initial_node_capacity;
    ctx->pool_size = 0;
    ctx->string_buffer = NULL;
    ctx->buffer_size = 0;
    return ctx;
}

void mdbook_free(MDBContext* ctx) {
    if (ctx) {
        if (ctx->node_pool) free(ctx->node_pool);
        if (ctx->string_buffer) free(ctx->string_buffer); // Safe cleanup
        free(ctx);
    }
}

static uint32_t allocate_node(MDBContext* ctx, MDBNodeType type) {
    if (ctx->pool_size >= ctx->pool_capacity) {
        ctx->pool_capacity *= 2;
        ctx->node_pool = (MDBNode*)realloc(ctx->node_pool, sizeof(MDBNode) * ctx->pool_capacity);
    }
    uint32_t index = ctx->pool_size++;
    MDBNode* node = &ctx->node_pool[index];
    memset(node, 0, sizeof(MDBNode)); // Zero-out properties
    node->type = type;
    node->first_child = UINT32_MAX;
    node->next_sibling = UINT32_MAX;
    return index;
}

// --- AST Builder State ---
typedef struct {
    uint32_t node_index;
    uint32_t last_child_index;
} StackFrame;

typedef struct {
    MDBContext* ctx;
    const char* original_text;
    StackFrame stack[256]; // Max nesting depth
    int stack_top;
} ParseState;

// Internal linker: Attaches a new node to the current parent
static void link_to_parent(ParseState* state, uint32_t new_node_idx) {
    if (state->stack_top < 0) return;
    
    uint32_t parent_idx = state->stack[state->stack_top].node_index;
    uint32_t last_child = state->stack[state->stack_top].last_child_index;

    if (last_child == UINT32_MAX) {
        state->ctx->node_pool[parent_idx].first_child = new_node_idx;
    } else {
        state->ctx->node_pool[last_child].next_sibling = new_node_idx;
    }
    state->stack[state->stack_top].last_child_index = new_node_idx;
}

// --- MD4C Callbacks ---
static int on_enter_block(MD_BLOCKTYPE type, void* detail, void* userdata) {
    ParseState* state = (ParseState*)userdata;
    // Map MD4C type to our explicit 32-bit constants
    MDBNodeType our_type = MDB_NODE_PARAGRAPH; 
    if (type == MD_BLOCK_H) our_type = MDB_NODE_HEADING;
    else if (type == MD_BLOCK_CODE) our_type = MDB_NODE_CODE;
    
    uint32_t node_idx = allocate_node(state->ctx, our_type);
    
    // Extract metadata
    if (type == MD_BLOCK_H && detail) {
        state->ctx->node_pool[node_idx].heading_level = ((MD_BLOCK_H_DETAIL*)detail)->level;
    }

    link_to_parent(state, node_idx);

    // Push to stack as the new current parent
    state->stack_top++;
    state->stack[state->stack_top].node_index = node_idx;
    state->stack[state->stack_top].last_child_index = UINT32_MAX;
    return 0;
}

static int on_leave_block(MD_BLOCKTYPE type, void* detail, void* userdata) {
    ParseState* state = (ParseState*)userdata;
    state->stack_top--; // Pop stack
    return 0;
}

static int on_text(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* userdata) {
    ParseState* state = (ParseState*)userdata;
    uint32_t node_idx = allocate_node(state->ctx, MDB_NODE_TEXT);
    MDBNode* node = &state->ctx->node_pool[node_idx];

    // Zero-copy offset calculation
    node->text_start = (uint32_t)(text - state->original_text);
    node->text_len = (uint32_t)size;

    link_to_parent(state, node_idx);
    return 0;
}

// --- Public Execution ---
int mdbook_parse(MDBContext* ctx, const char* markdown_text) {
    if (!ctx || !markdown_text) return -1;
    ctx->pool_size = 0; 
    
    uint32_t root_idx = allocate_node(ctx, MDB_NODE_ROOT);
    
    ParseState state;
    state.ctx = ctx;
    state.original_text = markdown_text;
    state.stack_top = 0;
    state.stack[0].node_index = root_idx;
    state.stack[0].last_child_index = UINT32_MAX;

    // Fully wired MD4C parser definition
    MD_PARSER parser = {
        0, // abi_version
        MD_DIALECT_GITHUB, // flags
        on_enter_block,
        on_leave_block,
        NULL, // enter_span (implement later for bold/italics)
        NULL, // leave_span
        on_text,
        NULL, // debug_log
        NULL  // syntax
    };

    // The actual parser invocation that was missing!
    md_parse(markdown_text, strlen(markdown_text), &parser, &state);
    return 0;
}

// A simple binary protocol header
typedef struct {
    char magic[4];         // "MDBK" to verify valid buffer
    uint32_t version;      // Protocol version
    uint32_t node_count;   // How many MDBNodes are in the payload
    uint32_t payload_size; // Size of the node array in bytes
} MDBHeader;

// Exports the arena to a single, flat byte buffer
uint8_t* mdbook_export_buffer(const MDBContext* ctx, size_t* out_size) {
    if (!ctx || ctx->pool_size == 0) {
        *out_size = 0;
        return NULL;
    }

    size_t header_size = sizeof(MDBHeader);
    size_t payload_size = ctx->pool_size * sizeof(MDBNode);
    size_t total_size = header_size + payload_size;

    // Allocate the contiguous buffer
    uint8_t* buffer = (uint8_t*)malloc(total_size);
    if (!buffer) return NULL;

    // 1. Write Header
    MDBHeader* header = (MDBHeader*)buffer;
    header->magic[0] = 'M'; header->magic[1] = 'D';
    header->magic[2] = 'B'; header->magic[3] = 'K';
    header->version = 1;
    header->node_count = ctx->pool_size;
    header->payload_size = (uint32_t)payload_size;

    // 2. Blast the nodes into the buffer (O(n) copy, practically instant)
    uint8_t* payload_dest = buffer + header_size;
    memcpy(payload_dest, ctx->node_pool, payload_size);

    *out_size = total_size;
    return buffer;
}
