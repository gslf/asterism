# The patches in these experiments target the original pre-integration engine.
# Extract it once per build directory, keeping the working tree untouched.
BASE := c6834f15a899811f52576109a747b6f844a12fa0
SRC := $(OUT)/$(BASE)/src
REFERENCE := $(OUT)/$(BASE)/.ready

$(REFERENCE): ../reference.mk
	mkdir -p $(dir $@)
	git -C ../.. archive $(BASE) src | tar -xf - -C $(dir $@)
	touch $@
