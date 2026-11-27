# Host (Linux, 32 bit) test build of the DS port: same game code, same SDL layer.
ROOT := ../..
SRCDIRS := source/common source/common/gfx source/common/map source/common/ui \
	source/smw source/smw/menu source/smw/menu/options source/smw/menu/network \
	source/smw/objects/blocks source/smw/objects/moving source/smw/objects/overmap \
	source/smw/player_components source/smw/ui source/smw/network
EXCLUDE := savepng.cpp MenuTemplate.cpp leveleditor.cpp worldeditor.cpp
GAME := $(filter-out $(addprefix %/,$(EXCLUDE)),$(foreach d,$(SRCDIRS),$(wildcard $(ROOT)/$(d)/*.cpp)))
DSSRC := $(ROOT)/ds/ds_video.cpp $(ROOT)/ds/ds_common.cpp $(ROOT)/ds/ds_iostream.cpp host_system.cpp host_audio.cpp
SRCS := $(GAME) $(DSSRC)
OBJS := $(patsubst %.cpp,obj/%.o,$(notdir $(SRCS)))
VPATH := $(sort $(dir $(SRCS)))
CXXFLAGS := -MMD -m32 -O1 -g -std=gnu++17 -D__NDS__ -DDS_HOST -DDS_VERIFY_BLIT -funsigned-char -DNETWORK_DISABLED -DNDEBUG \
	-fsanitize=address,undefined -fno-omit-frame-pointer \
	-I. -I$(ROOT)/ds -I$(ROOT)/source/common -I$(ROOT)/source/smw -I$(ROOT)/source/common_netplay \
	-w
LDFLAGS := -m32 -fsanitize=address,undefined
all: smwhost
obj/%.o: %.cpp
	@mkdir -p obj
	@$(CXX) $(CXXFLAGS) -c $< -o $@
smwhost: $(OBJS)
	$(CXX) $(LDFLAGS) -o $@ $(OBJS) -lz
clean:
	rm -rf obj smwhost
-include $(wildcard obj/*.d)
