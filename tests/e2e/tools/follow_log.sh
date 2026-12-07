#!/bin/bash
# Follows a container's log into a file, appending line by line:
#   tools/follow_log.sh <file> <docker logs args...>     (run it in the background)
# "docker logs -f > file" keeps the file open, and a runner reading it through
# Docker Desktop's bind mount then sees its size of when it was opened, the lines
# after that only much later (as tools/dcszero_run.sh notes); a file opened again
# for every line is seen at once.
file=$1; shift
docker logs -f "$@" 2>&1 | while IFS= read -r line || [ -n "$line" ]; do
    printf '%s\n' "$line" >> "$file"
done
