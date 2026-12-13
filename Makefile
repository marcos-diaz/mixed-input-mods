CXX      := x86_64-w64-mingw32-g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -D_WIN32_WINNT=0x0601 -DUNICODE -D_UNICODE
LDFLAGS  := -static -static-libgcc -static-libstdc++ -Wl,--enable-stdcall-fixup -s -luser32 -ldxguid

COMMON  := src/lib/dllmain.cpp src/lib/hook.cpp src/lib/gamepad.cpp src/lib/unity.cpp
HEADERS := $(wildcard src/headers/*.h)

# Game registry: $(call game, <id>, <dinput8|version|winmm|reframework>, <exe>)
define game
GAMES               += $(strip $(1))
EXE_$(strip $(1))   := $(strip $(3))
$(strip $(2))_GAMES += $(strip $(1))
endef

$(eval $(call game, control,                winmm,       Control_DX12.exe))
$(eval $(call game, dead_space,             dinput8,     Dead Space.exe))
$(eval $(call game, dusk,                   version,     Dusk.exe))
$(eval $(call game, dying_light_2,          version,     ph\work\bin\x64\DyingLightGame_x64_rwdi.exe))
$(eval $(call game, enshrouded,             dinput8,     enshrouded.exe))
$(eval $(call game, enter_the_gungeon,      version,     EtG.exe))
$(eval $(call game, horizon_forbidden_west, version,     HorizonForbiddenWest.exe))
$(eval $(call game, horizon_zero_dawn,      version,     HorizonZeroDawnRemastered.exe))
$(eval $(call game, metro_exodus,           dinput8,     MetroExodus.exe))
$(eval $(call game, outer_wilds,            version,     OuterWilds.exe))
$(eval $(call game, pragmata,               reframework, PRAGMATA.exe))
$(eval $(call game, prodeus,                version,     Prodeus.exe))
$(eval $(call game, resident_evil_2,        version,     re2.exe))
$(eval $(call game, roboquest,              version,     RoboQuest\Binaries\Win64\RoboQuest-Win64-Shipping.exe))
$(eval $(call game, the_witcher_3,          dinput8,     bin\x64_dx12\witcher3.exe))
$(eval $(call game, white_knuckle,          version,     White Knuckle.exe))

TARGETS := $(version_GAMES:%=build/%/version.dll) \
           $(dinput8_GAMES:%=build/%/dinput8.dll) \
           $(winmm_GAMES:%=build/%/winmm.dll) \
           $(reframework_GAMES:%=build/%/mixed_input.dll)

ifeq ($(OS),Windows_NT)
  MKDIR   = if not exist "$(subst /,\,$(1))" mkdir "$(subst /,\,$(1))"
  RMDIR   = if exist "$(subst /,\,$(1))" rmdir /S /Q "$(subst /,\,$(1))"
  VERIFY  = objdump -p $(TARGETS) | findstr /I /C:"DLL Name:" | findstr /I "libgcc libstdc++ winpthread mcfgthread" && exit /b 1 || exit /b 0
  INSTALL = winget install -e --id BrechtSanders.WinLibs.POSIX.UCRT --accept-source-agreements --accept-package-agreements
else
  MKDIR   = mkdir -p "$(1)"
  RMDIR   = rm -rf "$(1)"
  VERIFY  = ! x86_64-w64-mingw32-objdump -p $(TARGETS) | grep -iE 'DLL Name:.*(libgcc|libstdc\+\+|winpthread|mcfgthread)'
  INSTALL = sudo apt-get update && sudo apt-get install -y --no-install-recommends g++-mingw-w64-x86-64-win32 binutils-mingw-w64-x86-64
endif

INSTALL_DEST = next to '$(EXE_$*)'
build/%/mixed_input.dll: INSTALL_DEST = under 'reframework\plugins\' (requires REFramework next to '$(EXE_$*)')

define INSTALL_TXT
Copy '$(@F)' into your game folder $(INSTALL_DEST).
To uninstall, delete '$(@F)'.
endef

.PHONY: all clean install verify $(GAMES)
all: $(TARGETS)

$(GAMES:%=build/%):
	$(call MKDIR,$@)

$(dinput8_GAMES):     %: build/%/dinput8.dll
$(version_GAMES):     %: build/%/version.dll
$(winmm_GAMES):       %: build/%/winmm.dll
$(reframework_GAMES): %: build/%/mixed_input.dll

build/%/dinput8.dll: src/%.cpp $(COMMON) src/lib/dinput8.cpp src/lib/dinput8.def $(HEADERS) | build/%
	$(CXX) $(CXXFLAGS) -shared $(COMMON) src/lib/dinput8.cpp $< src/lib/dinput8.def $(LDFLAGS) -o $@
	$(file >$(@D)/install.txt,$(INSTALL_TXT))

build/%/version.dll: src/%.cpp $(COMMON) src/lib/version.cpp src/lib/version.def $(HEADERS) | build/%
	$(CXX) $(CXXFLAGS) -shared $(COMMON) src/lib/version.cpp $< src/lib/version.def $(LDFLAGS) -o $@
	$(file >$(@D)/install.txt,$(INSTALL_TXT))

build/%/winmm.dll: src/%.cpp $(COMMON) src/lib/winmm.cpp src/lib/winmm.def $(HEADERS) | build/%
	$(CXX) $(CXXFLAGS) -shared $(COMMON) src/lib/winmm.cpp $< src/lib/winmm.def $(LDFLAGS) -o $@
	$(file >$(@D)/install.txt,$(INSTALL_TXT))

build/%/mixed_input.dll: src/%.cpp src/lib/hook.cpp src/lib/gamepad.cpp src/lib/reframework.cpp $(HEADERS) | build/%
	$(CXX) $(CXXFLAGS) -shared src/lib/hook.cpp src/lib/gamepad.cpp src/lib/reframework.cpp $< $(LDFLAGS) -o $@
	$(file >$(@D)/install.txt,$(INSTALL_TXT))

install:
	$(INSTALL)

verify: $(TARGETS)
	$(VERIFY)

clean:
	$(call RMDIR,build)
