#!/bin/sh
# Every long option of "better-selector --help" must be in the bash, zsh and fish completions.
# Usage: tests/check-completions.sh PATH/TO/better-selector
set -eu
binary=$1
dir=$(cd "$(dirname "$0")/../data/completions" && pwd)
status=0
for option in $("$binary" --help | grep -oE '^ +(-[a-z], )?--[a-z-]+' | grep -oE -- '--[a-z-]+'); do
    name=${option#--}
    grep -q -- "$option" "$dir/better-selector.bash" || { echo "bash: $option is missing"; status=1; }
    grep -q -- "$option" "$dir/_better-selector" || { echo "zsh: $option is missing"; status=1; }
    grep -qE -- "-l $name( |\$)" "$dir/better-selector.fish" || { echo "fish: $option is missing"; status=1; }
done
exit $status
