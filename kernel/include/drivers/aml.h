#ifndef AML_H
#define AML_H
#include <types.h>

/* Load/reset during boot; evaluate in thread context. The default evaluation
 * never accesses hardware. A caller may supply explicit region handlers. */
enum aml_status {
    AML_OK = 0, AML_BAD_CODE = -1, AML_UNSUPPORTED = -2,
    AML_NOT_FOUND = -3, AML_TYPE = -4, AML_LIMIT = -5,
    AML_NO_MEMORY = -6, AML_DUPLICATE = -7, AML_IO = -8, AML_BOUNDS = -9
};
enum aml_type { AML_UNINITIALIZED = -1, AML_INTEGER, AML_STRING, AML_BUFFER, AML_PACKAGE, AML_VOID, AML_RUNTIME_PACKAGE, AML_REFERENCE, AML_RUNTIME_BUFFER, AML_BUFFER_REFERENCE };
struct aml_value {
    enum aml_type type;
    uint64_t integer;
    const uint8_t *data; /* borrowed AML encoding for Buffer/Package */
    size_t length;
    const char *scope; /* permanent namespace path for package evaluation */
    void *object; /* internal evaluation-owned object; never returned publicly */
};
#define AML_NAME_MAX 96
/* Immutable namespace enumeration after loading; callback may evaluate objects. */
typedef int (*aml_device_fn)(const char *path, void *context);
int aml_walk_devices(aml_device_fn fn, void *context);
int aml_child_path(const char *device, const char *name, char *out);
int aml_has_object(const char *path);
void aml_reset(unsigned revision);
/* Offset is relative to the AML payload (not the 36-byte ACPI header).
 * opcode is 0x5bXX for an extended opcode. On a nested error the diagnostic
 * identifies the innermost declaration being processed before rollback. */
struct aml_load_error {
    size_t offset;
    unsigned opcode;
    char scope[AML_NAME_MAX];
    int status;
    unsigned deferred_blocks, deferred_regions, opaque_fields;
};
int aml_load_diagnostic(const uint8_t *code, size_t length,
                        struct aml_load_error *error);
int aml_load(const uint8_t *code, size_t length);
unsigned aml_node_count(void);
int aml_evaluate(const char *path, const uint64_t *args, unsigned nargs,
                 struct aml_value *result);
/* Transfer one naturally aligned access unit (width in bytes).
 * region is the absolute namespace path of the OperationRegion.
 * The handler must validate the address against platform ownership and return
 * an AML status; it must not re-enter the interpreter. Caller serializes all
 * I/O-capable evaluations that can touch the same hardware. */
struct aml_region_io {
    void *context;
    unsigned allow_integer_store; /* caller serializes all mutable evaluations */
    void (*notify)(void *context, const char *device, uint64_t value);
    int (*access)(void *context, const char *region, unsigned space,
                  uint64_t address, unsigned width, int write, uint64_t *value);
};
int aml_evaluate_io(const char *path, const uint64_t *args, unsigned nargs,
                    const struct aml_region_io *io, struct aml_value *result);
/* Copy a buffer or string (string excludes its NUL terminator) out of a
 * completed evaluation. On AML_BOUNDS, actual reports the required size.
 * No pointer to temporary objects escapes the evaluation. */
int aml_evaluate_bytes(const char *path, const uint64_t *args, unsigned nargs,
                       const struct aml_region_io *io, enum aml_type type,
                       uint8_t *out, size_t capacity, size_t *actual);
/* Evaluate a method and copy its integer package elements before releasing
 * temporary AML objects. Non-integer elements are reported as AML_TYPE;
 * only the requested prefix is exported. */
int aml_evaluate_integer_package(const char *path, const uint64_t *args,
                                 unsigned nargs, const struct aml_region_io *io,
                                 unsigned count, uint64_t *out);
/* Evaluate consecutive elements once; returns AML_OK on success.
 * Missing trailing initializers or unsupported expressions fail explicitly. */
int aml_package_values(const struct aml_value *package, unsigned count,
                       const struct aml_region_io *io, struct aml_value *out);
int aml_package_element(const struct aml_value *package, unsigned index,
                        const struct aml_region_io *io, struct aml_value *result);
int aml_package_integer(const struct aml_value *package, unsigned index,
                        uint64_t *result);
/* Constant BufferSize only; data remains owned by the definition block. */
int aml_buffer_view(const struct aml_value *v, const uint8_t **data,
                    size_t *initialized, size_t *declared);
struct aml_resource {
    unsigned large, type, end;
    const uint8_t *data;
    size_t length;
};
int aml_resource_next(const uint8_t *data, size_t length, size_t *offset,
                      struct aml_resource *r);
#endif
