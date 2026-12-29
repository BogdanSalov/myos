#include <drivers/acpi_devices.h>
#include <shared/string.h>

int acpi_device_eval(const char *device, const char *name,
                     const struct aml_region_io *io, struct aml_value *v) {
    char path[AML_NAME_MAX];
    int rc = aml_child_path(device,name,path);
    return rc ? rc : aml_evaluate_io(path,NULL,0,io,v);
}

static int match(const struct aml_value *v, const char *hid, uint32_t eisa) {
    return (v->type == AML_STRING && v->length == strlen(hid) &&
            !memcmp(v->data,hid,v->length)) ||
           (v->type == AML_INTEGER && eisa && v->integer == eisa);
}

int acpi_device_is(const char *device, const char *hid, uint32_t eisa) {
    struct aml_value v, element;
    if(!acpi_device_eval(device,"_HID",NULL,&v) && match(&v,hid,eisa))
        return 1;
    if(acpi_device_eval(device,"_CID",NULL,&v))
        return 0;
    if(match(&v,hid,eisa))
        return 1;
    if(v.type == AML_PACKAGE && v.length) {
        for(unsigned i=0;i<v.data[0];++i)
            if(!aml_package_element(&v,i,NULL,&element) && match(&element,hid,eisa))
                return 1;
    }
    return 0;
}

int acpi_device_status(const char *device, const struct aml_region_io *io,
                       uint64_t *status) {
    struct aml_value v;
    int rc = acpi_device_eval(device,"_STA",io,&v);
    if(rc == AML_NOT_FOUND) {
        *status = 0x0f;
        return AML_OK;
    }
    if(rc)
        return rc;
    if(v.type != AML_INTEGER)
        return AML_TYPE;
    *status = v.integer;
    return AML_OK;
}
