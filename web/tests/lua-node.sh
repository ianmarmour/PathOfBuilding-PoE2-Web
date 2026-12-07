#!/bin/sh
# Runs the VM built for Node (make -C web/tests node) like a lua binary:
#   web/tests/run-specs.sh web/tests/lua-node.sh
exec node --stack-size=4000 "$(dirname "$0")/build/lua.js" "$@"
