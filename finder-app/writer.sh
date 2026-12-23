#!/bin/sh
if [ $# -lt 2 ]; then
    echo "Error: Two arguments required"
    exit 1
fi
writefile="$1"
writestr="$2"
mkdir -p "$(dirname "$writefile")"
if [ $? -ne 0 ]; then
    echo "Error: Could not create directory"
    exit 1
fi
echo "$writestr" > "$writefile"
if [ $? -ne 0 ]; then
    echo "Error: Could not write to file"
    exit 1
fi
