#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <drivers/aml.h>

static unsigned allocations;
void *kmalloc(size_t n) {
    void *p = malloc(n);
    if(p) ++allocations;
    return p;
}
void kfree(void *p) {
    if(p) { assert(allocations); --allocations; free(p); }
}
static const uint8_t dsdt[] = {
    0x08,'_','S','5','_',0x12,6,2,0x0a,5,0x0a,5,
    0x14,11,'A','D','D','0',2,0xa4,0x72,0x68,0x69,0,
    0x14,10,'L','O','O','P',0,0xa2,3,1,0xa3,
    0x08,'O','N','E','S',0xff,
    0x08,'R','E','S','0',0x11,8,0x0a,5,0x22,1,0,0x79,0
};
static const uint8_t ssdt[] = {
    0x10,18,'_','S','B','_',
    0x5b,0x82,11,'D','E','V','0',
    0x08,'X','_','_','_',1
};
static const uint8_t ssdt2[] = {
    0x10,17,0x2e,'_','S','B','_','D','E','V','0',
    0x08,'Y','_','_','_',0x0a,42
};
int main(void) {
    struct aml_value v;
    uint64_t x, args[] = {20,22};
    aml_reset(2);
    assert(aml_load(dsdt,sizeof(dsdt)) == AML_OK);
    assert(aml_node_count() == 5);
    assert(aml_evaluate("\\_S5_",NULL,0,&v) == AML_OK);
    assert(aml_package_integer(&v,0,&x) == AML_OK && x == 5);
    assert(aml_package_integer(&v,1,&x) == AML_OK && x == 5);
    assert(aml_package_integer(&v,2,&x) == AML_NOT_FOUND);
    assert(aml_evaluate("\\ADD0",args,2,&v) == AML_OK && v.integer == 42);
    assert(aml_evaluate("\\ADD0",args,1,&v) == AML_TYPE);
    assert(aml_evaluate("\\LOOP",NULL,0,&v) == AML_LIMIT);
    assert(aml_evaluate("\\ONES",NULL,0,&v) == AML_OK && v.integer == UINT64_MAX);
    assert(aml_evaluate("\\RES0",NULL,0,&v) == AML_OK);
    const uint8_t *data;
    size_t used, size, offset = 0;
    struct aml_resource r;
    assert(aml_buffer_view(&v,&data,&used,&size) == AML_OK && used == 5 && size == 5);
    assert(aml_resource_next(data,used,&offset,&r) == AML_OK && !r.large && r.type == 4 && r.length == 2);
    assert(aml_resource_next(data,used,&offset,&r) == AML_OK && r.end);
    assert(aml_resource_next(data,used,&offset,&r) == AML_NOT_FOUND);
    offset = 0;
    assert(aml_resource_next(data,1,&offset,&r) == AML_BAD_CODE && !offset);
    /* Hierarchical loading and reopening scopes across definition blocks. */
    assert(aml_load(ssdt,sizeof(ssdt)) == AML_OK);
    assert(aml_load(ssdt2,sizeof(ssdt2)) == AML_OK);
    assert(aml_evaluate("\\_SB_.DEV0.Y___",NULL,0,&v) == AML_OK && v.integer == 42);
    unsigned before = aml_node_count();
    static const uint8_t malformed[] = {0x08,'T','E','M','P',1,0x14,63};
    assert(aml_load(malformed,sizeof(malformed)) == AML_BAD_CODE);
    assert(aml_node_count() == before);
    assert(aml_evaluate("\\TEMP",NULL,0,&v) == AML_NOT_FOUND);
    assert(aml_load(dsdt,sizeof(dsdt)) == AML_DUPLICATE);
    assert(aml_node_count() == before);
    aml_reset(1);
    assert(!allocations);
    assert(aml_load(dsdt,sizeof(dsdt)) == AML_OK);
    assert(aml_evaluate("\\ONES",NULL,0,&v) == AML_OK && v.integer == UINT32_MAX);
    aml_reset(2);
    assert(!allocations);
    /* Prefix truncation must never retain a failed definition block. */
    for(size_t i=0;i<sizeof(dsdt);++i) {
        int rc = aml_load(dsdt,i);
        if(rc) assert(!aml_node_count() && !allocations);
        aml_reset(2);
        assert(!allocations);
    }
    puts("AML subset tests passed");
    return 0;
}
