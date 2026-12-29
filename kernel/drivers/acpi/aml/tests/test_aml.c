#include <assert.h>
#include <stdio.h>
#include <string.h>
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
static uint8_t registers[8];
static unsigned reads, writes;
static int mock_access(void *context, const char *region, unsigned space,
                       uint64_t address, unsigned width, int write, uint64_t *v) {
    (void)context;
    (void)region;
    assert(space == 1 && address >= 0x80 && address <= 0x87);
    unsigned off = (unsigned)(address - 0x80);
    assert(width <= sizeof(registers) - off && !(address & (width - 1)));
    if(write) {
        ++writes;
        for(unsigned i=0;i<width;++i)
            registers[off+i] = (uint8_t)(*v >> (8*i));
    } else {
        ++reads;
        *v = 0;
        for(unsigned i=0;i<width;++i)
            *v |= (uint64_t)registers[off+i] << (8*i);
    }
    return AML_OK;
}
static const uint8_t fields[] = {
    0x08,'B','A','S','E',0x0a,0x80,
    0x5b,0x80,'R','E','G','0',1,'B','A','S','E',0x0a,8,
    /* ByteAcc, preserve: skip 4 bits, then 12 bits across two bytes. */
    0x5b,0x81,13,'R','E','G','0',1,0,4,'C','R','O','S',12,
    /* WordAcc, write ones, 4 bits starting at bit 8. */
    0x5b,0x81,13,'R','E','G','0',0x22,0,8,'O','N','E','F',4,
    /* ByteAcc, write zeros, low nibble. */
    0x5b,0x81,11,'R','E','G','0',0x41,'Z','E','R','F',4,
    /* Out-of-range field: skip 64 bits (two-byte PkgLength). */
    0x5b,0x81,14,'R','E','G','0',1,0,0x40,4,'B','A','D','F',8,
    /* Method WRT0(Arg0): Store(Arg0,CROS); Return(CROS). */
    0x14,17,'W','R','T','0',1,0x70,0x68,'C','R','O','S',0xa4,'C','R','O','S',
    0x14,13,'W','O','N','E',1,0xa4,0x70,0x68,'O','N','E','F',
    0x14,13,'W','Z','E','R',1,0xa4,0x70,0x68,'Z','E','R','F'
};
static void test_fields(void) {
    struct aml_value v;
    struct aml_region_io io = { .access = mock_access };
    aml_reset(2);
    assert(aml_load(fields,sizeof(fields)) == AML_OK);
    registers[0] = 0xa5; registers[1] = 0xbc;
    assert(aml_evaluate("\\CROS",NULL,0,&v) == AML_UNSUPPORTED);
    assert(!reads && !writes);
    assert(aml_evaluate_io("\\CROS",NULL,0,&io,&v) == AML_OK && v.integer == 0xbca);
    uint64_t a = 0x123;
    assert(aml_evaluate_io("\\WRT0",&a,1,&io,&v) == AML_OK && v.integer == a);
    assert(registers[0] == 0x35 && registers[1] == 0x12);
    a = 5;
    assert(aml_evaluate_io("\\WONE",&a,1,&io,&v) == AML_OK);
    assert(registers[0] == 0xff && registers[1] == 0xf5);
    assert(aml_evaluate_io("\\WZER",&a,1,&io,&v) == AML_OK && registers[0] == 5);
    unsigned old = reads + writes;
    assert(aml_evaluate_io("\\BADF",NULL,0,&io,&v) == AML_BOUNDS);
    assert(old == reads + writes);
    aml_reset(2);
    assert(!allocations);
}
static unsigned device_seen, notifications;
static int see_device(const char *path, void *ctx) {
    (void)ctx;
    assert(!strcmp(path,"\\BAT0"));
    ++device_seen;
    return AML_OK;
}
static void test_notify(void *ctx, const char *path, uint64_t code) {
    (void)ctx;
    assert(!strcmp(path,"\\BAT0") && code==0x80);
    ++notifications;
}
static void test_device(void) {
    static const uint8_t code[] = {
        0x5b,0x82,12,'B','A','T','0',0x08,'_','S','T','A',0x0a,0x1f,
        0x08,'F','L','A','G',0,
        0x14,12,'S','E','T','0',1,0x70,0x68,'F','L','A','G',
        0x14,13,'N','O','T','0',0,0x86,'B','A','T','0',0x0a,0x80,
        0x14,16,'O','S','I','0',0,0xa4,'_','O','S','I',0x0d,'X','Y','Z',0
    };
    struct aml_value v;
    uint64_t arg=42;
    struct aml_region_io io={.notify=test_notify,.allow_integer_store=1};
    aml_reset(2);
    assert(aml_load(code,sizeof(code))==AML_OK);
    assert(aml_walk_devices(see_device,NULL)==AML_OK && device_seen==1);
    assert(aml_evaluate("\\BAT0._STA",NULL,0,&v)==AML_OK && v.integer==0x1f);
    assert(aml_evaluate("\\SET0",&arg,1,&v)==AML_UNSUPPORTED);
    assert(aml_evaluate_io("\\SET0",&arg,1,&io,&v)==AML_OK && v.type==AML_VOID);
    assert(aml_evaluate("\\FLAG",NULL,0,&v)==AML_OK && v.integer==42);
    assert(aml_evaluate_io("\\NOT0",NULL,0,&io,&v)==AML_OK && notifications==1);
    assert(aml_evaluate("\\OSI0",NULL,0,&v)==AML_OK && v.integer==0);
    aml_reset(2);
    assert(!allocations);
}
static void test_firmware_loader(void) {
    /* Constant module-level branches and arithmetic region operands. */
    static const uint8_t code[] = {
        0xa0,8,1,0x08,'B','A','S','E',1,
        0xa1,7,0x08,'B','A','S','E',0,
        0x5b,0x80,'R','E','G','0',1,0x72,'B','A','S','E',0x0a,0x7f,0,0x0a,8,
        0x5b,0x81,11,'R','E','G','0',1,'B','Y','T','0',8
    };
    struct aml_load_error err;
    struct aml_value v;
    struct aml_region_io io = {.access=mock_access};
    aml_reset(2);
    assert(aml_load_diagnostic(code,sizeof(code),&err)==AML_OK);
    assert(!err.status);
    registers[0]=0x35;
    assert(aml_evaluate_io("\\BYT0",NULL,0,&io,&v)==AML_OK && v.integer==0x35);
    unsigned before=aml_node_count();
    static const uint8_t nested[] = {
        0x5b,0x82,7,'D','E','V','0',0x5b,0xfe
    };
    assert(aml_load_diagnostic(nested,sizeof(nested),&err)==AML_UNSUPPORTED);
    assert(err.status==AML_UNSUPPORTED && err.offset==7 && err.opcode==0x5bfe);
    assert(!strcmp(err.scope,"\\DEV0") && aml_node_count()==before);
    /* A non-null arithmetic target must not be silently executed or ignored. */
    static const uint8_t write_region[] = {
        0x5b,0x80,'R','E','G','1',1,0x72,1,1,'B','A','S','E',1
    };
    assert(aml_load_diagnostic(write_region,sizeof(write_region),&err)==AML_UNSUPPORTED);
    assert(err.offset==0 && err.opcode==0x5b80 && aml_node_count()==before);
    aml_reset(2);
    assert(!allocations);
}
static void test_deferred_firmware(void) {
    static const uint8_t code[]={
        0x5b,0x80,'R','E','G','0',1,0x0a,0x80,0x0a,8,
        0x5b,0x81,11,'R','E','G','0',1,'A','D','D','R',8,
        /* Field-dependent address, as in Acer P1E0. */
        0x5b,0x80,'R','E','G','1',1,'A','D','D','R',0x0a,8,
        0x5b,0x81,11,'R','E','G','1',1,'D','Y','N','0',8,
        /* Conditional declaration: do not guess a register value. */
        0xa0,13,0x93,'A','D','D','R',0,0x08,'H','I','D','0',1,
        0x08,'B','U','F','0',0x11,7,0x0a,4,0,0,0,0,
        0x8a,'B','U','F','0',0,'B','F','L','0',
        0x5b,0x86,15,'A','D','D','R','D','Y','N','0',1,'I','D','X','0',8,
        0x08,'L','A','S','T',1
    };
    struct aml_load_error err;
    struct aml_value v;
    struct aml_region_io io={.access=mock_access};
    aml_reset(2);
    unsigned old=reads+writes;
    assert(aml_load_diagnostic(code,sizeof(code),&err)==AML_OK);
    assert(err.deferred_blocks==1 && err.deferred_regions==1 && err.opaque_fields==2);
    assert(aml_has_object("\\BFL0") && aml_has_object("\\IDX0"));
    assert(!aml_has_object("\\HID0") && aml_has_object("\\LAST"));
    assert(aml_evaluate_io("\\DYN0",NULL,0,&io,&v)==AML_UNSUPPORTED);
    assert(aml_evaluate_io("\\IDX0",NULL,0,&io,&v)==AML_UNSUPPORTED);
    assert(reads+writes==old);
    aml_reset(2);
    assert(!allocations);
}
static void test_runtime_packages(void) {
    /* A battery-like method constructs a local package, updates it through
     * Index, reads it back with DerefOf and returns it to a wrapper. */
    static const uint8_t code[]={
        0x14,49,'P','K','G','0',1,
        0x08,'P','B','S','T',0x12,6,4,0,1,0,1,
        0x70,0x68,0x88,'P','B','S','T',1,0,
        0x70,0x83,0x88,'P','B','S','T',1,0,0x88,'P','B','S','T',0x0a,2,0,
        0xa4,'P','B','S','T',
        0x14,12,'W','R','A','P',1,0xa4,'P','K','G','0',0x68,
        /* Variable package with two initializers. */
        0x14,12,'V','A','R','0',0,0xa4,0x13,4,0x0a,2,1
    };
    struct aml_value v;
    uint64_t arg=42,out[4];
    aml_reset(2);
    assert(aml_load(code,sizeof(code))==AML_OK);
    unsigned before=allocations;
    int rc=aml_evaluate_integer_package("\\WRAP",&arg,1,NULL,4,out);
    if(rc) fprintf(stderr,"nested package evaluation returned %d\n",rc);
    assert(rc==AML_OK);
    assert(out[0]==0 && out[1]==42 && out[2]==42 && out[3]==1);
    assert(allocations==before);
    assert(aml_evaluate("\\PKG0",&arg,1,&v)==AML_UNSUPPORTED);
    assert(allocations==before);
    assert(aml_evaluate_integer_package("\\VAR0",NULL,0,NULL,1,out)==AML_OK && out[0]==1);
    assert(aml_evaluate_integer_package("\\VAR0",NULL,0,NULL,2,out)==AML_TYPE);
    assert(allocations==before);
    aml_reset(2);
    assert(!allocations);
}
static void test_runtime_buffers(void) {
    static const uint8_t code[]={
        0x14,0x39,0x42,0x57,0x52,0x30,0x00,0x08,0x42,0x55,0x46,0x30,0x11,0x05,0x0a,0x04,
        0xaa,0xbb,0x8b,0x42,0x55,0x46,0x30,0x01,0x57,0x52,0x44,0x30,0x70,0x0b,0x34,0x12,
        0x57,0x52,0x44,0x30,0x8d,0x42,0x55,0x46,0x30,0x0a,0x03,0x42,0x49,0x54,0x30,0x70,
        0x00,0x42,0x49,0x54,0x30,0xa4,0x42,0x55,0x46,0x30,0x14,0x2b,0x46,0x4c,0x44,0x30,
        0x00,0x08,0x42,0x55,0x46,0x30,0x11,0x05,0x0a,0x02,0xff,0x00,0x5b,0x13,0x42,0x55,
        0x46,0x30,0x0a,0x06,0x0a,0x05,0x42,0x46,0x30,0x30,0x70,0x0a,0x12,0x42,0x46,0x30,
        0x30,0xa4,0x42,0x46,0x30,0x30,0x14,0x1b,0x49,0x58,0x42,0x30,0x00,0x70,0x11,0x05,
        0x0a,0x02,0x10,0x20,0x60,0x70,0x0a,0x55,0x88,0x60,0x01,0x00,0xa4,0x83,0x88,0x60,
        0x01,0x00,0x14,0x15,0x44,0x59,0x4e,0x30,0x01,0x08,0x42,0x55,0x46,0x30,0x11,0x03,
        0x68,0xa5,0xa4,0x87,0x42,0x55,0x46,0x30,0x14,0x1b,0x42,0x41,0x44,0x30,0x00,0x08,
        0x42,0x55,0x46,0x30,0x11,0x03,0x01,0xaa,0x8a,0x42,0x55,0x46,0x30,0x00,0x42,0x41,
        0x44,0x46,0xa4,0x00,0x14,0x14,0x42,0x49,0x47,0x30,0x01,0x08,0x42,0x55,0x46,0x30,
        0x11,0x02,0x68,0xa4,0x87,0x42,0x55,0x46,0x30,0x14,0x11,0x49,0x4e,0x54,0x30,0x00,
        0xa4,0x99,0x0d,0x30,0x78,0x31,0x32,0x33,0x34,0x00,0x00,0x14,0x10,0x49,0x4e,0x54,
        0x31,0x00,0xa4,0x99,0x11,0x06,0x0a,0x03,0x34,0x12,0x00,0x00,0x14,0x0c,0x48,0x45,
        0x58,0x30,0x00,0xa4,0x98,0x0b,0x34,0x12,0x00,0x14,0x0c,0x44,0x45,0x43,0x30,0x00,
        0xa4,0x97,0x0b,0xd2,0x04,0x00,0x14,0x13,0x53,0x54,0x52,0x30,0x00,0xa4,0x9c,0x11,
        0x08,0x0a,0x05,0x41,0x42,0x00,0x43,0x44,0xff,0x00,0x14,0x0e,0x54,0x4f,0x42,0x30,
        0x00,0xa4,0x96,0x0d,0x41,0x42,0x43,0x00,0x00,0x14,0x0c,0x54,0x4f,0x42,0x31,0x00,
        0xa4,0x96,0x0b,0x34,0x12,0x00,0x14,0x1f,0x4f,0x56,0x46,0x30,0x00,0xa4,0x99,0x0d,
        0x31,0x38,0x34,0x34,0x36,0x37,0x34,0x34,0x30,0x37,0x33,0x37,0x30,0x39,0x35,0x35,
        0x31,0x36,0x31,0x36,0x00,0x00,
    };
    uint8_t bytes[16];
    size_t actual;
    struct aml_value v;
    uint64_t size=9;
    aml_reset(2);
    assert(aml_load(code,sizeof(code))==AML_OK);
    unsigned before=allocations;
    assert(aml_evaluate_bytes("\\BWR0",NULL,0,NULL,AML_BUFFER,bytes,sizeof(bytes),&actual)==AML_OK);
    assert(actual==4 && bytes[0]==0xa2 && bytes[1]==0x34 && bytes[2]==0x12 && !bytes[3]);
    assert(aml_evaluate("\\BWR0",NULL,0,&v)==AML_UNSUPPORTED);
    assert(aml_evaluate("\\FLD0",NULL,0,&v)==AML_OK && v.integer==0x12);
    assert(aml_evaluate("\\IXB0",NULL,0,&v)==AML_OK && v.integer==0x55);
    assert(aml_evaluate("\\DYN0",&size,1,&v)==AML_OK && v.integer==9);
    assert(aml_evaluate("\\BAD0",NULL,0,&v)==AML_BOUNDS);
    size=65536;
    assert(aml_evaluate("\\BIG0",&size,1,&v)==AML_LIMIT);
    assert(aml_evaluate("\\INT0",NULL,0,&v)==AML_OK && v.integer==0x1234);
    assert(aml_evaluate("\\INT1",NULL,0,&v)==AML_OK && v.integer==0x1234);
    assert(aml_evaluate("\\OVF0",NULL,0,&v)==AML_BOUNDS);
    assert(aml_evaluate_bytes("\\HEX0",NULL,0,NULL,AML_STRING,bytes,2,&actual)==AML_BOUNDS && actual==6);
    assert(aml_evaluate_bytes("\\HEX0",NULL,0,NULL,AML_STRING,bytes,sizeof(bytes),&actual)==AML_OK);
    assert(actual==6 && !memcmp(bytes,"0x1234",6));
    assert(aml_evaluate_bytes("\\DEC0",NULL,0,NULL,AML_STRING,bytes,sizeof(bytes),&actual)==AML_OK);
    assert(actual==4 && !memcmp(bytes,"1234",4));
    assert(aml_evaluate_bytes("\\STR0",NULL,0,NULL,AML_STRING,bytes,sizeof(bytes),&actual)==AML_OK);
    assert(actual==2 && !memcmp(bytes,"AB",2));
    assert(aml_evaluate_bytes("\\TOB0",NULL,0,NULL,AML_BUFFER,bytes,sizeof(bytes),&actual)==AML_OK);
    assert(actual==4 && !memcmp(bytes,"ABC",4));
    assert(aml_evaluate_bytes("\\TOB1",NULL,0,NULL,AML_BUFFER,bytes,sizeof(bytes),&actual)==AML_OK);
    assert(actual==8 && bytes[0]==0x34 && bytes[1]==0x12 && !bytes[7]);
    assert(allocations==before);
    aml_reset(1);
    assert(aml_load(code,sizeof(code))==AML_OK);
    assert(aml_evaluate_bytes("\\TOB1",NULL,0,NULL,AML_BUFFER,bytes,sizeof(bytes),&actual)==AML_OK);
    assert(actual==4 && bytes[0]==0x34 && bytes[1]==0x12 && !bytes[3]);
    aml_reset(2);
    assert(!allocations);
}
 /* Local firmware diagnostic. Keep tables in memory until namespace reset;
 * never install an I/O handler, and never upload the user's firmware to CI. */
static int probe_tables(int argc,char **argv) {
    uint8_t *tables[64]={0};
    int failed=0;
    if(argc>65) return 1;
    aml_reset(2);
    for(int i=1;i<argc;++i) {
        FILE *file=fopen(argv[i],"rb");
        if(!file) { perror(argv[i]); failed=1; continue; }
        if(fseek(file,0,SEEK_END)) { fclose(file); failed=1; continue; }
        long size=ftell(file);
        if(size<36 || size>16*1024*1024 || fseek(file,0,SEEK_SET)) {
            fclose(file); failed=1; continue;
        }
        uint8_t *b=malloc((size_t)size);
        if(!b || fread(b,1,(size_t)size,file)!=(size_t)size) {
            free(b); fclose(file); failed=1; continue;
        }
        fclose(file);
        unsigned checksum=0;
        for(long j=0;j<size;++j) checksum=(checksum+b[j])&255;
        uint32_t length=(uint32_t)b[4] | (uint32_t)b[5]<<8 |
                        (uint32_t)b[6]<<16 | (uint32_t)b[7]<<24;
        if(checksum || length!=(uint32_t)size ||
           (memcmp(b,"DSDT",4) && memcmp(b,"SSDT",4))) {
            fprintf(stderr,"%s: invalid ACPI header or checksum\n",argv[i]);
            free(b); failed=1; continue;
        }
        if(i==1 && !memcmp(b,"DSDT",4)) aml_reset(b[8]);
        tables[i-1]=b;
        struct aml_load_error err;
        int rc=aml_load_diagnostic(b+36,(size_t)size-36,&err);
        if(rc) {
            fprintf(stderr,"%s: %d at table offset 0x%zx opcode 0x%x scope %s\n",
                    argv[i],rc,err.offset+36,err.opcode,err.scope);
            failed=1;
        } else {
            printf("%s: accepted (%u nodes total, %u deferred blocks, %u deferred regions, %u opaque fields)\n",
                   argv[i],aml_node_count(),err.deferred_blocks,err.deferred_regions,err.opaque_fields);
        }
    }
    aml_reset(2);
    for(int i=1;i<argc;++i) free(tables[i-1]);
    assert(!allocations);
    return failed;
}
int main(int argc,char **argv) {
    if(argc>1) return probe_tables(argc,argv);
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
    test_fields();
    test_device();
    test_firmware_loader();
    test_deferred_firmware();
    test_runtime_packages();
    test_runtime_buffers();
    puts("AML subset tests passed");
    return 0;
}
