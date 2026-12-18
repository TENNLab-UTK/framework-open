sed -e 's/generative/legacy/' \
    -e '/discrete/s/$/,\n  "threshold_inclusive": false/' \
    -e '/discrete/s/$/,\n  "spike_value_factor": 1/' \
    params/risp_f.txt
