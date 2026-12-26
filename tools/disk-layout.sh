# Shared GPT layout for both disk image creation and USB installation.
ESP_GUID=C12A7328-F81F-11D2-BA4B-00A0C93EC93B
ROOT_GUID=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7
LINUX_GUID=0FC63DAF-8483-4772-8E79-3D69D8477DE4
ESP_LABEL=MYOSEFI
ROOT_LABEL=MYOSROOT
ESP_START=2048
ESP_SECTORS=131072
ROOT_START=$((ESP_START + ESP_SECTORS))

myos_partition_table() {
    printf 'label: gpt\nstart=%s, size=%s, type=%s, name="%s"\n' \
        "$ESP_START" "$ESP_SECTORS" "$ESP_GUID" "$ESP_LABEL"
    printf 'start=%s, type=%s, name="%s"\n' "$ROOT_START" "$ROOT_GUID" "$ROOT_LABEL"
}

myos_boot_config() {
    local args="root=UUID=$1${BOOT_ARGS:+ $BOOT_ARGS}"
    [ "${#args}" -le 255 ] || { echo "UBS command line exceeds 255 bytes" >&2; return 1; }
    printf '%s' "$args"
}
