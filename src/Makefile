SDK ?= PengVIn/crates/pengvin-mod/include
CFLAGS ?= -O2
COMMON = -std=c11 -Wall -Wextra -Werror -I$(SDK) $(CFLAGS)
LDLIBS = -pthread -l:libopus.so.0 -lm

mgv_voice.so: mgv.c profile.h voice.h tv.h tv_pack.h $(SDK)/pengvin_mod.h
	$(CC) $(COMMON) -fvisibility=hidden -fPIC -shared -Wl,-z,defs,-z,relro,-z,now -o $@ mgv.c $(LDLIBS)

samples: samples.c voice.h
	$(CC) $(COMMON) -Wno-unused-function -o $@ samples.c $(LDLIBS)

host_test: host_test.c bench.h handoff_test.h $(SDK)/pengvin_mod.h
	$(CC) $(COMMON) -o $@ host_test.c -ldl -lm -pthread

tv_test: tv_test.c room_test.h $(SDK)/pengvin_mod.h
	$(CC) $(COMMON) -o $@ tv_test.c -ldl -pthread -lm

discovery_test: discovery_test.c voice.h
	$(CC) $(COMMON) -Wno-unused-function -o $@ discovery_test.c $(LDLIBS)

index_test: index_test.c voice.h
	$(CC) $(COMMON) -Wno-unused-function -o $@ index_test.c $(LDLIBS)

radio_test: radio_test.c mgv.c profile.h voice.h tv.h tv_pack.h $(SDK)/pengvin_mod.h
	$(CC) $(COMMON) -o $@ radio_test.c $(LDLIBS)

cache_test: cache_test.c mgv.c profile.h voice.h tv.h tv_pack.h $(SDK)/pengvin_mod.h
	$(CC) $(COMMON) -o $@ cache_test.c $(LDLIBS)

test-cache: cache_test
	./cache_test

.PHONY: test test-perf test-cache test-discovery test-index test-radio test-catalog release
test-catalog:
	python3 release.py --metadata-only

release: test
	python3 release.py $(RELEASE_ARGS)

test-radio: radio_test
	./radio_test

INDEX ?= fixture/voices.idx
test-index: index_test
	./index_test "$(INDEX)"

test-discovery: discovery_test
	./discovery_test

test-perf: mgv_voice.so host_test
	python3 bench.py --check --loads 64:1 65:1 256:65 128 129 256 257
	python3 lookup_bench.py

test: test-catalog test-perf test-cache test-radio test-discovery test-index mgv_voice.so samples host_test tv_test
	./samples fixture
	python3 fixtures.py ./host_test
	python3 verify.py
	python3 tv_test.py
	python3 update_test.py
