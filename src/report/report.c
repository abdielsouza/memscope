#include "memscope/report.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>
#include <yyjson.h>

/* Render the same report data in a compact form intended for interactive use. */
void report_print(const SharedReport *report, int exit_code) {
    const TrackerStats *stats = &report->stats;

    printf("\n");
    printf("    MemScope v0.1.0\n");
    printf("===================================\n");
    printf("\n MEMORY ALLOCATION SUMMARY\n\n");
    printf(" Total allocations: %zu\n", stats->total_allocations);
    printf(" Total frees: %zu\n", stats->total_frees);
    printf(" Total reallocations: %zu\n", stats->total_reallocations);
    printf("\n MEMORY USAGE\n\n");
    printf(" Current memory: %zu bytes\n", stats->current_bytes);
    printf(" Peak memory: %zu bytes\n", stats->peak_bytes);
    printf(" Active allocations: %zu\n", stats->active_allocations);
    printf(" Dropped allocations: %zu\n", stats->dropped_allocations);
    printf(" Unknown frees: %zu\n", stats->unknown_frees);
    printf("===================================\n");
    printf("\n Process exit code: %d\n", exit_code);
}

/*
 * Build the stable, versioned JSON object in memory, then write it to the
 * caller's stream. yyjson owns the document; the serialized buffer is freed
 * separately after fwrite.
 */
int report_write_json(const SharedReport *report, int exit_code, FILE *output) {
    if (report == NULL || output == NULL) {
        return -1;
    }

    const TrackerStats *stats = &report->stats;

    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);

    if (doc == NULL) {
        return -1;
    }

    char *json = NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);

    if (root == NULL) {
        goto cleanup;
    }

    yyjson_mut_doc_set_root(doc, root);

    /* Keep process status, allocation counters, and memory measurements grouped by domain. */
    if (!yyjson_mut_obj_add_uint(doc, root, "schema_version", 1) ||
        !yyjson_mut_obj_add_str(doc, root, "tool", "MemScope") ||
        !yyjson_mut_obj_add_str(doc, root, "version", "0.1.0")) {
        goto cleanup;
    }

    yyjson_mut_val *process = yyjson_mut_obj(doc);

    if (process == NULL ||
        !yyjson_mut_obj_add_int(doc, process, "exit_code", exit_code) ||
        !yyjson_mut_obj_add_val(doc, root, "process", process)) {
        goto cleanup;
    }

    yyjson_mut_val *allocations = yyjson_mut_obj(doc);

    if (allocations == NULL ||
        !yyjson_mut_obj_add_uint(doc, allocations, "total", (uint64_t) stats->total_allocations) ||
        !yyjson_mut_obj_add_uint(doc, allocations, "frees", (uint64_t) stats->total_frees) ||
        !yyjson_mut_obj_add_uint(doc, allocations, "reallocations", (uint64_t) stats->total_reallocations) ||
        !yyjson_mut_obj_add_uint(doc, allocations, "active", (uint64_t) stats->active_allocations) ||
        !yyjson_mut_obj_add_uint(doc, allocations, "dropped", (uint64_t) stats->dropped_allocations) ||
        !yyjson_mut_obj_add_uint(doc, allocations, "unknown_frees", (uint64_t) stats->unknown_frees) ||
        !yyjson_mut_obj_add_val(doc, root, "allocations", allocations)) {
        goto cleanup;
    }

    yyjson_mut_val *memory = yyjson_mut_obj(doc);

    if (memory == NULL ||
        !yyjson_mut_obj_add_uint(doc, memory, "current_bytes", (uint64_t) stats->current_bytes) ||
        !yyjson_mut_obj_add_uint(doc, memory, "peak_bytes", (uint64_t) stats->peak_bytes) ||
        !yyjson_mut_obj_add_val(doc, root, "memory", memory)) {
        goto cleanup;
    }

    size_t json_size = 0;

    json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, &json_size);

    if (json == NULL) {
        goto cleanup;
    }

    size_t written = fwrite(json, 1, json_size, output);

    int result = written == json_size ? 0 : -1;

    if (ferror(output)) {
        result = -1;
    }

    free(json);
    yyjson_mut_doc_free(doc);

    return result;

cleanup:
    free(json);
    yyjson_mut_doc_free(doc);
    return -1;
}