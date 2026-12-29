#ifndef AML_H
#define AML_H
#include <types.h>

/* Boot-time table loading, then read-only namespace evaluation in thread context.
 * No hardware access or global AML mutation is enabled by this implementation. */
enum aml_status {
    AML_OK = 0, AML_BAD_CODE = -1, AML_UNSUPPORTED = -2,
    AML_NOT_FOUND = -3, AML_TYPE = -4, AML_LIMIT = -5,
    AML_NO_MEMORY = -6, AML_DUPLICATE = -7
};
enum aml_type { AML_UNINITIALIZED = -1, AML_INTEGER, AML_STRING, AML_BUFFER, AML_PACKAGE };
struct aml_value {
    enum aml_type type;
    uint64_t integer;
    const uint8_t *data; /* borrowed AML encoding for Buffer/Package */
    size_t length;
    const char *scope; /* permanent namespace path for package evaluation */
};
void aml_reset(unsigned revision);
int aml_load(const uint8_t *code, size_t length);
unsigned aml_node_count(void);
int aml_evaluate(const char *path, const uint64_t *args, unsigned nargs,
                 struct aml_value *result);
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
