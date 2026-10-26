jobs=$(nproc 2>/dev/null || echo 4)
if [[ ${OMP_NUM_THREADS:-} =~ ^[1-9][0-9]*$ ]]; then
    jobs=$OMP_NUM_THREADS
fi
if [[ " ${MAKEFLAGS:-} " =~ [[:space:]](-?j[[:space:]]*|--jobs=)([1-9][0-9]*)[[:space:]] ]]; then
    jobs=${BASH_REMATCH[2]}
fi
((jobs <= 256)) || jobs=256
