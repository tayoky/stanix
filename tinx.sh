#!/bin/sh

# tinx bootstrap script

tinx_bootstrap_project () {
	PROJECT="$1"
	GIT="$2"
	COMMIT="$3"
	PROJECT_SOURCE_DIR="$BOOTSTRAP_DIR/$PROJECT"
	PROJECT_BUILD_DIR="$BOOTSTRAP_DIR/build-$PROJECT"
	
	test -f "$PROJECT_BUILD_DIR/.tinx-bootstrapped-$COMMIT" && return 0

	mkdir -p "$PROJECT_SOURCE_DIR"
	if ! test -d "$PROJECT_SOURCE_DIR/.git" ; then
       		 # just -b to avoid warning
        	git -C "$PROJECT_SOURCE_DIR" init -b master
    	fi

    	if git -C "$PROJECT_SOURCE_DIR" remote get-url origin 2>/dev/null >/dev/null ; then
		git -C "$PROJECT_SOURCE_DIR" remote set-url origin "$GIT"
	else
		git -C "$PROJECT_SOURCE_DIR" remote add origin "$GIT"
    	fi

	git -C "$PROJECT_SOURCE_DIR" fetch origin "$COMMIT"
	git -C "$PROJECT_SOURCE_DIR" checkout "$COMMIT"

	mkdir -p "$PROJECT_BUILD_DIR"
	(
		export LIBRARY_PATH="$BOOTSTRAP_ENV/lib:$LIBRARY_PATH"
	export CPATH="$BOOTSTRAP_ENV/include:$CPATH"
		(cd "$PROJECT_BUILD_DIR" && "$PROJECT_SOURCE_DIR/configure" --prefix="$BOOTSTRAP_ENV")
		make -C "$PROJECT_BUILD_DIR"
		make -C "$PROJECT_BUILD_DIR" install
	)

	touch "$PROJECT_BUILD_DIR/.tinx-bootstrapped-$COMMIT"
}

tinx_bootstrap () {
	tinx_bootstrap_project "libutils" "https://github.com/stanix-org/libutils" "d718745faaa78704e57ba7775420cc04c34b515a"
	tinx_bootstrap_project "libtoml" "https://github.com/stanix-org/libtoml" "754a07da2a3dae81af73509083c1a0230f039bba"
	tinx_bootstrap_project "tinx" "https://github.com/stanix-org/tinx" "b0fbefdb9f9a88d34d66fb4201ffc1b26bdfc8e8"
}

BUILD_DIR="$PWD"

NEXT_IS_BUILD="no"
for i in "$@" ; do
	if test "$NEXT_IS_BUILD" = "yes" ; then
		BUILD_DIR="$(realpath "$i")"
		NEXT_IS_BUILD="no"
		continue
	fi
	case "$i" in
		-C)
			NEXT_IS_BUILD="yes"
			;;
		-*)
			;;
		*)
			break
			;;
	esac
done

if test "$NEXT_IS_BUILD" = "yes" ; then
	echo "tinx : -C requires an argument" >&2
	exit 1
fi

BOOTSTRAP_DIR="$BUILD_DIR/bootstrap"
BOOTSTRAP_ENV="$BOOTSTRAP_DIR/env"
set -e

mkdir -p "$BOOTSTRAP_ENV/lib" "$BOOTSTRAP_ENV/bin" "$BOOTSTRAP_ENV/include"
export PATH="$BOOTSTRAP_ENV/bin:$PATH"
export LD_LIBRARY_PATH="$BOOTSTRAP_ENV/lib:$LD_LIBRARY_PATH"

tinx_bootstrap

# passthrough the arguments to the real tinx binary
tinx "$@"
