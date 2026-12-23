LOCAL_PATH := $(call my-dir)/..
include $(CLEAR_VARS)
LOCAL_MODULE := JoltBump
LOCAL_CPP_EXTENSION := .cpp
JOLT_SRC := $(shell cd $(LOCAL_PATH) && find Jolt -name '*.cpp')
LOCAL_SRC_FILES := main.cpp physics.cpp mod/logger.cpp $(JOLT_SRC)
LOCAL_C_INCLUDES := $(LOCAL_PATH)
LOCAL_CXXFLAGS += -O2 -DNDEBUG -std=c++17 -mfloat-abi=softfp -ffunction-sections -fdata-sections
LOCAL_LDFLAGS += -Wl,--gc-sections
LOCAL_LDLIBS += -llog
include $(BUILD_SHARED_LIBRARY)
