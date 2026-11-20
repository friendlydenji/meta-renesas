SUMMARY = "Realtime scheduling experiment"
LICENSE = "GPLv2"
LIC_FILES_CHKSUM = "file://rt_gate_lab.c;beginline=1;endline=1;md5=50d2ba0afecd20f74c12a4bdbcfcfe61"

inherit module

SRC_URI = "file://Makefile \
           file://rt_gate_lab.c \
"

S = "${WORKDIR}"

# Makefile của bộ thử dùng KDIR để tìm cây kernel.
EXTRA_OEMAKE += "KDIR=${STAGING_KERNEL_DIR}"

# Makefile hiện tại chưa có target modules_install.
do_install() {
    install -d ${D}${nonarch_base_libdir}/modules/${KERNEL_VERSION}/extra
    install -m 0644 ${S}/rt_gate_lab.ko \
        ${D}${nonarch_base_libdir}/modules/${KERNEL_VERSION}/extra/
}