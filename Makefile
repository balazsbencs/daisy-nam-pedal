TARGET = NamPlatform

LIBDAISY_DIR  = third_party/libDaisy
DAISYSP_DIR   = third_party/DaisySP
SYSTEM_FILES_DIR = $(LIBDAISY_DIR)/core

# --- project sources --------------------------------------------------------
CPP_SOURCES = \
  main.cpp \
  SdramHeap.cpp \
  NamEmbeddedStubs.cpp \
  BootloaderCommand.cpp \
  QspiStorage.cpp \
  AudioEngine.cpp \
  Eq3.cpp \
  PedalEffects.cpp \
  RealFft128.cpp \
  PartitionedConvolver.cpp \
  QuadEncoder.cpp \
  IRLoader.cpp \
  ModelManager.cpp \
  PresetManager.cpp \
  Controls.cpp \
  TunerDetector.cpp \
  Ui.cpp \
  display/st7789_driver.cpp \
  display/display_renderer.cpp \
  nam-binary-loader/namb/get_dsp_namb.cpp \
  NeuralAmpModelerCore/NAM/activations.cpp \
  NeuralAmpModelerCore/NAM/conv1d.cpp \
  NeuralAmpModelerCore/NAM/convnet.cpp \
  NeuralAmpModelerCore/NAM/dsp.cpp \
  NeuralAmpModelerCore/NAM/linear.cpp \
  NeuralAmpModelerCore/NAM/lstm.cpp \
  NeuralAmpModelerCore/NAM/ring_buffer.cpp \
  NeuralAmpModelerCore/NAM/util.cpp \
  NeuralAmpModelerCore/NAM/wavenet/model.cpp \
  NeuralAmpModelerCore/NAM/wavenet/a2_fast.cpp

# display stack from the user's other project (copy or symlink ./display/)
# Uncomment when you drop the files in:
# CPP_SOURCES += display/st7789_driver.cpp display/display_manager.cpp \
#                display/display_renderer.cpp

C_INCLUDES = \
  -I. \
  -Idisplay \
  -INeuralAmpModelerCore \
  -INeuralAmpModelerCore/Dependencies/eigen \
  -INeuralAmpModelerCore/Dependencies/nlohmann \
  -Inam-binary-loader

# --- build config -----------------------------------------------------------
# BOOT_QSPI is mandatory: the app is ~600 KB of code, which exceeds the
# STM32H750's 128 KB internal flash. Models/IRs live in the same QSPI chip
# at 0x90200000 (see data_format.h). DO NOT change this to BOOT_SRAM.
APP_TYPE = BOOT_QSPI

CPP_STANDARD = -std=gnu++17
OPT = -O3
LDFLAGS = -u _printf_float

# No SD card, no FatFS.
# USE_FATFS = 1   <-- intentionally omitted

C_DEFS = \
  -DNAM_ENABLE_REALTIME_EFFECTS=1 \
  -DNAM_SAMPLE_FLOAT \
  -DNAM_USE_INLINE_GEMM \
  -DNAM_ENABLE_A2_FAST \
  -DNAM_ENABLE_A2_INT16=1 \
  -DNAM_DISABLE_SLIMMABLE_WAVENET \
  -D__ARM_ARCH_7EM__ \
  -DUSE_ARM_DSP \
  -DARM_DSP_CONFIG_TABLES \
  -DARM_FFT_ALLOW_TABLES \
  -DARM_TABLE_TWIDDLECOEF_F32_64 \
  -DARM_TABLE_BITREVIDX_FLT_64 \
  -DARM_TABLE_TWIDDLECOEF_RFFT_F32_128

# pipe8 schedules 8-cycle/p SMLAD with zero back-to-back loads across K6, K15 and 1x1.
# A2_K6_PAIRED=1 remains a shorthand for the previous LDRD experiment.
A2_K6_PAIRED ?= 0
A2_K6_SCHEDULE ?= $(if $(filter 1,$(A2_K6_PAIRED)),paired,pipe8)
K6_SCHEDULES = base offset spread paired pipe8
ifeq ($(filter $(K6_SCHEDULES),$(A2_K6_SCHEDULE)),)
$(error A2_K6_SCHEDULE must be one of $(K6_SCHEDULES))
endif
K6_ID_base = 0
K6_ID_offset = 1
K6_ID_spread = 2
K6_ID_paired = 3
K6_ID_pipe8 = 4
C_DEFS += -DNAM_A2_K6_SCHEDULE=$(K6_ID_$(A2_K6_SCHEDULE))

# Optional nano-only build: make A2_NANO_ONLY=1
A2_NANO_ONLY ?= 0
ifeq ($(A2_NANO_ONLY),1)
C_DEFS += -DNAM_A2_NANO_ONLY
endif

# Profiling build: make AUDIO_DIAGNOSTICS=1
AUDIO_DIAGNOSTICS ?= 0
ifeq ($(AUDIO_DIAGNOSTICS),1)
C_DEFS += -DNAM_ENABLE_AUDIO_DIAGNOSTICS=1
LDFLAGS += -Wl,--wrap=HAL_DMA_IRQHandler
CPP_SOURCES += IrBenchmark.cpp
endif

C_SOURCES += \
  $(LIBDAISY_DIR)/Drivers/CMSIS-DSP/Source/CommonTables/arm_common_tables.c \
  $(LIBDAISY_DIR)/Drivers/CMSIS-DSP/Source/CommonTables/arm_const_structs.c \
  $(LIBDAISY_DIR)/Drivers/CMSIS-DSP/Source/TransformFunctions/arm_bitreversal2.c \
  $(LIBDAISY_DIR)/Drivers/CMSIS-DSP/Source/TransformFunctions/arm_cfft_f32.c \
  $(LIBDAISY_DIR)/Drivers/CMSIS-DSP/Source/TransformFunctions/arm_cfft_init_f32.c \
  $(LIBDAISY_DIR)/Drivers/CMSIS-DSP/Source/TransformFunctions/arm_cfft_radix8_f32.c \
  $(LIBDAISY_DIR)/Drivers/CMSIS-DSP/Source/TransformFunctions/arm_rfft_fast_f32.c \
  $(LIBDAISY_DIR)/Drivers/CMSIS-DSP/Source/TransformFunctions/arm_rfft_fast_init_f32.c

# Pull in the libDaisy master build rules (also picks up DAISYSP_DIR).
include $(SYSTEM_FILES_DIR)/Makefile

CPPFLAGS += -fexceptions -ffast-math -funroll-loops -ftree-vectorize \
            -fmove-loop-invariants

# ---------------------------------------------------------------------------
# Data image — pack default models, IRs, and presets into a QSPI flash image.
# Flash it with:  ./tools/flash_data.sh data_image.bin
# ---------------------------------------------------------------------------
.PHONY: data-image
data-image:
	python3 tools/build_data_image.py data/ -o data_image.bin
