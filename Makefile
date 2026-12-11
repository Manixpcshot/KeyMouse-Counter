# KeyMouse Counter — build with MinGW-w64
CXX      ?= x86_64-w64-mingw32-g++
CXXFLAGS = -O2 -std=c++17 -DUNICODE -D_UNICODE -Wall -Wextra -mwindows
LDFLAGS  = -lgdiplus -lgdi32 -luser32 -lshell32 -ldwmapi -lcomctl32 -lwinmm -lshlwapi -lole32 -lwinhttp -lcomdlg32
SRC      = src/main.cpp src/ui.cpp src/overlay.cpp src/storage.cpp src/tracker.cpp src/hud.cpp src/updater.cpp
TARGET   = KeyMouseCounter.exe

all: $(TARGET)

$(TARGET): $(SRC)
	$(CXX) $(CXXFLAGS) -o $@ $(SRC) $(LDFLAGS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
