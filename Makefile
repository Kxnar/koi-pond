CXXFLAGS += -std=c++17 -O3 -Wall -Wextra -fPIC
all: libpond.so koi-lock
libpond.so: pond.cpp
	$(CXX) $(CXXFLAGS) -shared $< -o $@ $$(pkg-config --cflags --libs cairo)
koi-lock: lock.cpp pond.cpp
	$(CXX) $(CXXFLAGS) $< -o $@ $$(pkg-config --cflags cairo)
