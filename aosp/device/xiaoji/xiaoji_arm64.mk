# xiaoji_arm64: Android 13 for the xiaoji engine (browser tab, android.xiaonux.dev).
#
# Starts from the emulator's sdk_phone64_arm64 and keeps a phone UI
# (SystemUI, Launcher3, Settings, PackageInstaller, DocumentsUI), but drops
# what a tab can't use or doesn't need: telephony, the product app bundle
# (Calendar, Contacts, Camera, Gallery, Music, ...), and the boot animation.
# 64-bit only: the engine runs ARM64, not ARM32.

QEMU_USE_SYSTEM_EXT_PARTITIONS := true
PRODUCT_USE_DYNAMIC_PARTITIONS := true
PRODUCT_ENFORCE_ARTIFACT_PATH_REQUIREMENTS := relaxed
PRODUCT_BROKEN_VERIFY_USES_LIBRARIES := true

# system: the GSI system image, 64-bit only.
$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit_only.mk)
$(call inherit-product, device/xiaoji/xiaoji_system.mk)

# system_ext: SystemUI, Launcher3QuickStep, Settings (no telephony_system_ext). Provision stays: its HOME activity
# writes DEVICE_PROVISIONED and USER_SETUP_COMPLETE, then disables itself (B16).
$(call inherit-product, $(SRC_TARGET_DIR)/product/handheld_system_ext.mk)

# product: media only (no handheld_product/aosp_product app bundle).
$(call inherit-product, $(SRC_TARGET_DIR)/product/media_product.mk)

# vendor: the arm64 emulator's vendor side, unchanged for now.
# No radio (docs/features.md: telephony "never"): skips telephony_vendor.mk (rild and friends) and the radio HAL manifest.
# Set before the vendor makefiles are inherited, which read it.
EMULATOR_DISABLE_RADIO := true
$(call inherit-product, device/generic/goldfish/arm64-vendor.mk)
$(call inherit-product, device/xiaoji/xiaoji_emulator64_vendor.mk)
$(call inherit-product, device/generic/goldfish/emulator64_arm64/device.mk)

# The engine runs guest code at about 100 million instructions a second on the host (B16), so a service that is quick on a
# device runs past the 20 s service timeout here: SystemUIService's onCreate did, and the ANR killed SystemUI. The timeout
# is ActiveServices.SERVICE_TIMEOUT, scaled by Build.HW_TIMEOUT_MULTIPLIER (ro.hw_timeout_multiplier), the framework's
# knob for slow hardware. This widens the timeouts; it does not make the boot faster.
PRODUCT_PROPERTY_OVERRIDES += \
    ro.hw_timeout_multiplier=4 \
    ro.config.low_ram=true \
    debug.sf.nobootanimation=1 \
    dalvik.vm.heapgrowthlimit=128m \
    dalvik.vm.heapsize=256m

# vndservicemanager: the vendor binder's context manager (/dev/vndbinder). The composer and the other vendor
# HALs look services up there. base_vendor.mk (which lists it) is not inherited by this product.
PRODUCT_PACKAGES += vndservicemanager

# Networks off (B16, docs/boot.md): the features are not declared (permissions/handheld_core_hardware.xml, and
# xiaoji_vendor.mk drops the wifi and bluetooth feature XMLs), so the framework starts no Wi-Fi, Bluetooth, UWB, NFC or
# telephony service. A PRODUCT_PACKAGES filter here does not work: base_system.mk and the goldfish makefiles are
# inherited, and their words are collected from each file, so the packages they add stay (see docs/boot.md B16).
# No framework reader of ro.radio.noril was found in frameworks/base, frameworks/opt/telephony or
# packages/services/Telephony, so the property is set for the request, and has no effect on the platform.
PRODUCT_PROPERTY_OVERRIDES += ro.radio.noril=yes

# The demo (docs/demo.md): launcher, SystemUI, Settings, Files (DocumentsUI) and Calculator.
# ExactCalculator: AOSP's Calculator (device/xiaoji/apps/ExactCalculator, sources fetched by tools/remote-build.sh).
# xiaoji_lean: overrides the inherited packages the demo does not use (device/xiaoji/lean/Android.mk).
PRODUCT_PACKAGES += \
    ExactCalculator \
    xiaoji_lean

# AOT (docs/demo.md): apps without a profile are preopted with "verify" (dexpreopt.go: no profile, no default
# filter: "quicken", which is "verify" since Android 12), so ART interprets and JIT-compiles them at run time, on the
# engine's one core. The demo apps are compiled in full ("speed") at build time instead. system_server (services.jar
# and the APEX system server jars) is already "speed" (dexpreopt's default for system server jars), as is
# SettingsProvider (a system server app).
PRODUCT_DEXPREOPT_SPEED_APPS += \
    Launcher3QuickStep \
    SystemUI \
    Settings \
    DocumentsUI \
    ExactCalculator

# No background dexopt (BackgroundDexOptService): the demo apps are compiled already, and a dexopt job would run
# dex2oat on the engine's one core while a visitor uses the phone.
PRODUCT_PROPERTY_OVERRIDES += pm.dexopt.disable_bg_dexopt=true

PRODUCT_BRAND := Android
PRODUCT_NAME := xiaoji_arm64
PRODUCT_DEVICE := xiaoji_arm64
PRODUCT_MODEL := XiaoJi
PRODUCT_MANUFACTURER := XiaoJi

# ADB off by default (docs/features.md: ADB is a developer pack). userdebug puts persist.sys.usb.config=adb in
# /system/build.prop; /product/etc/build.prop is read last and a non-ro property takes the last value, so this wins.
# With ADB on, system_server's AdbDebuggingManager thread retries the adbd socket (which nothing serves) and was the
# largest single thread of the idle phone's load report (docs/demo.md).
PRODUCT_PRODUCT_PROPERTIES += persist.sys.usb.config=none

# Tethering is hidden (docs/network.md, "Hidden"): the device has no hotspot. The goldfish tethering overlay that named
# its wlan interfaces is dropped from xiaoji_vendor.mk for the same reason.
PRODUCT_PRODUCT_PROPERTIES += ro.tether.denied=true
