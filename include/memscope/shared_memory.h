#ifndef MEMSCOPE_SHARED_MEMORY_H
#define MEMSCOPE_SHARED_MEMORY_H

/** Attach the hook to the report region named by MEMSCOPE_SHM_NAME, if set. */
void memscope_shared_initialize(void);

/** Publish a consistent live snapshot for a connected monitor. */
void memscope_shared_publish(void);

/** Snapshot tracker statistics, publish completion, and detach from the region. */
void memscope_shared_finalize(void);

/** Publish a hook initialization failure and detach from an attached report. */
void memscope_shared_fail(void);

#endif