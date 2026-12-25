# Keep the first ASan report for each distinct top frame (function and source line), count the rest.
# Everything outside ASan reports (UBSan lines, the harness summary) passes through.
/==[0-9]+==ERROR: AddressSanitizer/ { inrep = 1; buf = $0; key = ""; next }
inrep {
  buf = buf "\n" $0
  if (key == "" && $1 == "#0") { k = $0; sub(/^ *#0 0x[0-9a-f]+ in /, "", k); sub(ROOT "/", "", k); key = k }
  if ($0 ~ /^SUMMARY: AddressSanitizer/) {
    inrep = 0
    if (!(key in seen)) { print buf; fflush() }
    seen[key]++
  }
  next
}
{ print; fflush() }
END { for (k in seen) printf "ASAN-SITE\t%d\t%s\n", seen[k], k }
