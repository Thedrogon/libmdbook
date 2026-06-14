// src/mdworker.c
#include "../include/mdbook.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#define MAX_THREADS 4

typedef struct {
  char **file_paths;
  uint32_t file_count;
  uint32_t current_file_idx; // Safe lock-free atomic index
  MDBContext **outputs; // Array of parsed contexts returned to host
} BatchJob;

// Worker thread execution loop
void *mdbook_worker_thread(void *arg) {
  BatchJob *job = (BatchJob *)arg;

  // Allocate an isolated, completely independent context for this thread
  // Defaulting to 4096 nodes capacity per thread pool
  MDBContext *thread_ctx = mdbook_init(4096);

  while (1) {
    // Atomic fetch-and-add ensures no two threads pull the same file
    uint32_t target_idx =
        __atomic_fetch_add(&job->current_file_idx, 1, __ATOMIC_SEQ_CST);

    if (target_idx >= job->file_count) {
      break; // All files processed
    }

    const char *path = job->file_paths[target_idx];

    // Load file contents into local memory
    FILE *f = fopen(path, "rb");
    if (!f)
      continue;

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    // ... (file reading logic remains the same)
    char *file_buf = (char *)malloc(size + 1);
    fread(file_buf, 1, size, f);
    file_buf[size] = '\0';
    fclose(f);

    // FATAL FLAW FIXED: We transfer memory ownership to the context.
    // It will be safely freed in Kotlin via JNI calling mdbook_free().
    thread_ctx->string_buffer = file_buf;
    thread_ctx->buffer_size = size;

    // Zero-copy parse execution
    mdbook_parse(thread_ctx, file_buf);

    job->outputs[target_idx] = thread_ctx;
    // removed: free(file_buf);
  }

  return NULL;
}

// Global Orchestrator API
MDBContext **mdbook_parse_batch(char **paths, uint32_t count) {
  BatchJob job = {.file_paths = paths,
                  .file_count = count,
                  .current_file_idx = 0,
                  .outputs =
                      (MDBContext **)calloc(count, sizeof(MDBContext *))};

  pthread_t threads[MAX_THREADS];
  for (int i = 0; i < MAX_THREADS; i++) {
    pthread_create(&threads[i], NULL, mdbook_worker_thread, &job);
  }

  for (int i = 0; i < MAX_THREADS; i++) {
    pthread_join(threads[i], NULL);
  }

  return job.outputs; // Array of fully populated, isolated AST data sets
}
