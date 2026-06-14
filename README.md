# libmdbook: High-Performance Markdown Engine Architecture
## Technical Reference and Integration Documentation

## Project Structure
```c
libmdbook/
├── include/
│   ├── mdbook.h        # Clean, unified public interface
│   └── md4c.h          # Statically embedded MD4C parser definitions
├── src/
│   ├── mdbook.c        # Arena allocations, token-to-node translations
│   ├── md4c.c          # The pure MD4C token parsing engine
│   └── mdworker.c      # Multi-threaded batch file system handling
└── Makefile/CMakeLists.txt
```

### 1. Executive Summary

Performance and efficiency is the key to a successful software project. `libmdbook` is a highly optimized, cross-platform Markdown parsing engine written in strict, dependency-free C. Designed to bypass the overhead of traditional DOM-based or object-heavy parsers, its primary function is to ingest Markdown text and emit a tightly packed, 32-byte-aligned Abstract Syntax Tree (AST) in a raw binary buffer.

The engine relies on a zero-copy memory model, eliminating heap fragmentation and garbage collection thrashing. It is purpose-built to sit securely behind a Native Development Kit (NDK) boundary, supplying zero-overhead data to higher-level frontends. It scales seamlessly from a native Linux development environment directly into mobile runtimes via Kotlin and JNI. As a modular, dependency-free core, it is also structurally primed for open-source community contributions.

### 2. Architectural Philosophy

The engine discards standard pointer-based tree structures in favor of Data-Oriented Design (DOD). 

  #### 2.1. Zero-Copy Memory Model
  
  When Markdown text is ingested, `libmdbook` does not duplicate strings. Instead, it computes 32-bit integer offsets pointing directly to the pinned source string. This completely eliminates `malloc` calls for string allocation and bypasses `memcpy` overhead during the parsing phase.

  #### 2.2. The Arena Allocator

  Traditional parsers allocate memory per node, causing severe CPU cache misses and heap fragmentation. `libmdbook` utilizes a contiguous Arena Allocator. Upon initialization, a single block of memory is reserved. AST nodes are carved out sequentially. When the document is closed, a single $O(1)$ `free()` operation destroys the entire tree instantly. 

  #### 2.3. Static Monolithic Integration
  
  The engine statically embeds a heavily modified, stripped-down fork of `MD4C`. By excising the HTML parsing automaton and dynamically linked function pointers, the compiler achieves aggressive Link-Time Optimization (LTO). This results in a smaller binary footprint, fewer branch mispredictions, and an execution path strictly tailored to native UI rendering.

### 3. Core Data Structures

The predictability of memory layout is paramount. Data structures are strictly aligned to ensure safe binary serialization across foreign function interfaces.

  #### 3.1. The Node Layout (`MDBNode`)
  Every AST element is represented by a strictly 32-byte structure. This fits perfectly into standard 64-byte CPU cache lines, ensuring rapid traversal without compiler-injected padding.

```c
typedef uint32_t MDBNodeType;

typedef struct {
    MDBNodeType type;      // 4 bytes (e.g., MDB_NODE_PARAGRAPH, MDB_NODE_HEADING)
    uint32_t text_start;   // 4 bytes (Offset in pinned UTF-8 string)
    uint32_t text_len;     // 4 bytes (Length of text slice)
    uint32_t first_child;  // 4 bytes (Array index of first child)
    uint32_t next_sibling; // 4 bytes (Array index of next sibling)

    uint8_t heading_level; // 1 byte  (1-6)
    uint8_t is_remote;     // 1 byte  (1 if http/https, 0 if local path)
    uint16_t _padding;     // 2 bytes (Explicit alignment padding)
    uint32_t attr_start;   // 4 bytes (URL/Path offset)
    uint32_t attr_len;     // 4 bytes (URL/Path length)
} MDBNode; // Total: 32 bytes

```

  #### 3.2. The Context State (`MDBContext`)
  The master state holding the Arena pool. It operates independently per thread to ensure thread safety without mutex locking.

```c
typedef struct {
    MDBNode* node_pool;       // Contiguous array of nodes
    uint32_t pool_capacity;   // Current maximum nodes
    uint32_t pool_size;       // Number of allocated nodes
    char* string_buffer;      // Pointer to the host-owned string buffer
    size_t buffer_size;       // Length of the buffer
} MDBContext;

```

### 4. Engine Data Flow & Pipeline

The execution pipeline transforms flat text into a queryable binary buffer through the following stages:

* **Initialization (`mdbook_init`)**: The host application requests an `MDBContext` with an initial node capacity.
* **Ingestion (`mdbook_parse`)**: The host passes a UTF-8 character pointer. `libmdbook` instantiates a `ParseState` stack frame array to maintain $O(1)$ hierarchy linking.
* **Tokenization**: The embedded MD4C core scans the text. On block entry, text match, or block exit, it triggers statically linked callbacks.
* **Node Allocation**: The callback requests an `MDBNode` from the arena, assigns properties, calculates string offsets, and wires `first_child` / `next_sibling` indices.
* **Serialization (`mdbook_export_buffer`)**: A 16-byte protocol header is prepended to the raw `node_pool` memory block, exporting the entire AST as a flat byte array.

### 5. Multi-Threaded Batch Orchestration

Processing hundreds of files sequentially stalls the host application. To facilitate horizontal scaling, the engine implements a Lock-Free Thread Worker Queue (`mdworker.c`).

* **Zero Contention**: Every POSIX thread (`pthread`) receives its own isolated `MDBContext`.
* **Atomic Dispatch**: A global `uint32_t` index distributes file paths to idle workers using compiler-level atomic built-ins (`__atomic_fetch_add`), eliminating the need for slow mutex locks.
* **Memory Ownership**: Worker threads load file buffers, hand memory ownership directly to the thread-local `MDBContext`, and yield a fully parsed AST back to the orchestrator array.

### 6. Client Integration & Portability

The engine produces an architecture-agnostic binary payload, making it universally portable across operating systems and hardware architectures.

  #### 6.1. Avoiding JNI Object Instantiation

  Instantiating thousands of Java or Kotlin objects from C via JNI per document is computationally prohibitive. `libmdbook` circumvents this bottleneck by passing the serialized byte buffer directly to the JVM.

  #### 6.2. Native ByteBuffer Access

  On the frontend, the client maps the C memory block using `java.nio.ByteBuffer` configured to `ByteOrder.nativeOrder()`. 

  * **Node extraction** becomes simple offset math: `buffer.getInt(16 + (index * 32))`.
  * **String extraction** uses `String.substring(text_start, text_start + text_len)` against the original, pinned Markdown string.

  This guarantees that the UI layer only allocates memory for text it is actively rendering, keeping the client completely immune to out-of-memory crashes or garbage collection stuttering during large document ingestion.

  #### 6.3. The Kotlin JNI Boundary and Memory Pinning

  To achieve true zero-copy processing on Android, the JNI bridge must ensure that the JVM Garbage Collector does not relocate the original Markdown string while the C engine operates on it. This is managed through explicit memory pinning via standard JNI environment functions.

  When passing the `String` from Kotlin to the native environment, the native layer invokes `GetStringUTFChars`. This either pins the existing string in the JVM heap or creates a direct native copy if the JVM requires it. The native pointer is then fed into `mdbook_parse`.

```c
// JNI Implementation (C)
extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_engine_mdbook_MDBookCore_parseNative(JNIEnv* env, jobject thiz, jstring markdown) {
    // 1. Pin the string memory
    const char* raw_text = env->GetStringUTFChars(markdown, nullptr);
    
    // 2. Initialize thread-local engine
    MDBContext* ctx = mdbook_init(4096);
    
    // 3. Parse (Zero-copy offsets generated here)
    mdbook_parse(ctx, raw_text);
    
    // 4. Export the binary AST
    size_t buffer_size = 0;
    uint8_t* raw_buffer = mdbook_export_buffer(ctx, &buffer_size);
    
    // 5. Transfer to JVM Byte Array
    jbyteArray result = env->NewByteArray(buffer_size);
    env->SetByteArrayRegion(result, 0, buffer_size, reinterpret_cast<const jbyte*>(raw_buffer));
    
    // 6. Cleanup C memory and release the JVM string lock
    free(raw_buffer);
    mdbook_free(ctx);
    env->ReleaseStringUTFChars(markdown, raw_text);
    
    return result;
}

```
By structuring the JNI layer this way, the memory footprint on the Android device remains strictly bound to the size of the initial text and the exported byte array. There are no dangling C pointers left in the JVM heap.

### 7. AST Traversal and Rendering Strategy

Because `libmdbook` utilizes a Data-Oriented flat array rather than a traditional pointer-based tree, the client-side parsing mechanism must be adapted to read offsets.

  #### 7.1. Cache-Friendly Iteration

  The `MDBNode` structure defines `first_child` and `next_sibling` as `uint32_t` integer indices, not pointers. To reconstruct the document flow in a UI framework (such as Jetpack Compose), the client implements an iterative, index-based traversal algorithm.

  Starting at index 0 (the `MDB_NODE_ROOT`), the rendering engine reads the `first_child` index. It then processes that node and loops through the `next_sibling` indices until it encounters `UINT32_MAX` (the standard terminator for empty references).

  #### 7.2. View Holder Virtualization

  For UI efficiency, the frontend should not eagerly inflate views for the entire AST. Instead, it scans the root-level sibling nodes (typically paragraphs, headings, and code blocks) and maps them to a lazy-loaded list implementation. The offset variables (`text_start` and `text_len`) are only resolved into localized strings at the exact moment the node scrolls into the user's viewport.

### 8. Handling Remote and Local Assets

The engine routes asset resolution cleanly between the native client and the underlying operating system.

  #### 8.1. The `is_remote` Flag

  When the engine encounters an image or link token (`![alt](uri)`), it inspects the URI string prefix. If the protocol indicates a remote request (`http://` or `https://`), the `is_remote` property in the `MDBNode` is flipped to `1`.

  #### 8.2. Platform-Specific Path Normalization

  If `is_remote` is `0`, the URI is treated as a local path. It is the responsibility of the host application to prefix this relative path with the absolute local file system directory where the markdown note resides. This decoupling ensures that the C engine remains completely agnostic to the host OS file system constraints, functioning identically across mobile runtimes and containerized web environments.

### 9. Memory Lifecycle & Safety Guarantees

Performance and efficiency is the key to a successful software project, which means memory leaks are categorically unacceptable. `libmdbook` enforces a strict memory lifecycle bound to the `MDBContext`.

* **Atomic Exporters**: The `mdbook_export_buffer` function allocates the final binary array, making it the only memory that crosses the JNI/WASM boundary.
* **O(1) Arena Wipes**: Calling `mdbook_free(ctx)` issues a single hardware-level deallocation for the entire AST node pool. No recursive tree-walking destructors are used, guaranteeing constant-time tear-down regardless of document complexity.
* **Thread Isolation Safety**: Because the batch worker queue provisions a distinct `MDBContext` for every thread, a segfault or parsing failure in one document cannot corrupt the memory space of concurrent parsing jobs.

### 10. Open Source Architecture & Extensibility

The engine is engineered as a monolithic static core to eliminate dependency hell, making it an ideal foundation for open-source expansion.
To extend `libmdbook` to support custom Markdown dialects (e.g., specific math-block parsers or diagram syntax):

* **Token Registration**: Add the new block type constant to the `MDBNodeType` definitions in `mdbook.h`.
* **Parser Wiring**: Hook the token into the statically embedded `md4c.c` tokenizer logic.
* **Callback Mapping**: Route the token extraction through `mdbook_enter_block` to allocate the specific node properties in the arena.

Because the AST is decoupled from the UI, modifying the parser requires zero changes to the JVM bindings. The downstream client merely needs to map the new 32-bit integer constant in its UI renderer switch-statement.
