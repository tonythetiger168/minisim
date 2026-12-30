#!/bin/sh
# Interop with other IEEE 1735 tools: envelopes msim did not make.
#
#   protect_interop.sh <msim> <openssl> <source dir> <work dir>
#
# Every envelope here is built with the openssl command line tool alone, in
# the shapes another vendor's encryptor emits, and none of them passes
# through msimprotect. What this can show is what a published format and a
# public key allow: that msim opens a version 3 envelope and an IEEE 1800
# clause 34 envelope it did not make, picks its own tool block out of
# several, honours the rights in it, and reads CR LF files. What it cannot
# show is opening an envelope encrypted only for a commercial tool: that
# needs that vendor's private key, which minisim does not have.
set -eu
MSIM=$1; OPENSSL=$2; SRC=$3; OUT=$4
T=$SRC/tests/protect
rm -rf "$OUT"; mkdir -p "$OUT"; cd "$OUT" || exit 1

fail() { echo "FAIL: $*"; echo "--- output"; cat log 2>/dev/null; exit 1; }
want() { grep -qF -- "$1" log || fail "expected: $1"; }
hex() { od -An -v -tx1 "$1" | tr -d ' \n'; }

"$OPENSSL" genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out acme.pem 2>/dev/null
"$OPENSSL" pkey -in acme.pem -pubout -out acme_pub.pem

# The cleartext run everything is compared against.
"$MSIM" "$T/interop_ip.sv" "$T/interop_tb.sv" > plain.log 2>&1 || fail "the plain run failed"
grep -qF "tb: y=55" plain.log || fail "the plain run should print tb: y=55"

# ---- a version 3 envelope another eTool could have written ----------------
# The root key goes in the low 64 bytes of a random number below the modulus
# (5.4.3); its first half is the AES-256-CBC key of the data block and its
# second half the HMAC-SHA512 key of the signature (5.4.1).
"$OPENSSL" rand -out root.bin 64
R=$(hex root.bin)
AESK=$(printf %s "$R" | cut -c1-64)
MACK=$(printf %s "$R" | cut -c65-128)
MODB=$(( $("$OPENSSL" rsa -pubin -in acme_pub.pem -noout -modulus | sed 's/Modulus=//' | wc -c) / 2 ))
printf '\000' > pt.bin
"$OPENSSL" rand $(( MODB - 65 )) >> pt.bin
cat root.bin >> pt.bin
"$OPENSSL" pkeyutl -encrypt -pubin -inkey acme_pub.pem -pkeyopt rsa_padding_mode:none -in pt.bin -out kb.bin
"$OPENSSL" base64 -in kb.bin -out kb.b64
"$OPENSSL" rand -out iv.bin 16
"$OPENSSL" enc -aes-256-cbc -K "$AESK" -iv "$(hex iv.bin)" -in "$T/interop_ip.sv" -out ct.bin
cat iv.bin ct.bin > data.bin
"$OPENSSL" base64 -in data.bin -out db.b64

# A tool block for a vendor we have no key for comes first: msim must walk
# past it to its own (5.4.2), and must not be upset by the agent and author
# pragmas or by a right it knows.
{
  echo '`pragma protect begin_protected'
  echo '`pragma protect version=3'
  echo '`pragma protect encrypt_agent="other_vendor_protect", encrypt_agent_info="4.2"'
  echo '`pragma protect author="Third Party IP", author_info="core rev 2"'
  echo '`pragma protect data_method="aes256-cbc-hmac-sha512"'
  echo '`pragma protect begin_toolblock'
  echo '`pragma protect key_keyowner="Other Vendor", key_keyname="ov-2026"'
  echo '`pragma protect key_method="rsa_no_padding"'
  echo '`pragma protect key_block'
  echo 'Zm9yIGEgdG9vbCB3ZSBoYXZlIG5vIGtleSBmb3I='
  echo '`pragma protect end_toolblock'
  echo '`pragma protect begin_toolblock'
  echo '`pragma protect key_keyowner="Acme", key_keyname="acme-1"'
  echo '`pragma protect key_method="rsa_no_padding"'
  echo '`pragma protect key_block'
  cat kb.b64
  echo '`pragma protect control visibility = "interface"'
  echo '`pragma protect end_toolblock'
  echo '`pragma protect data_block'
  cat db.b64
  printf '`pragma protect end_protected'
} > body.txt
"$OPENSSL" dgst -sha512 -mac HMAC -macopt hexkey:"$MACK" -binary -out sig.bin body.txt
{ cat body.txt; printf '="%s"\n' "$("$OPENSSL" base64 -A -in sig.bin)"; } > v3.svp

"$MSIM" -keyfile Acme:acme-1=acme.pem v3.svp "$T/interop_tb.sv" > log 2>&1 || fail "the version 3 envelope did not run"
want "tb: y=55"
# The rights of that tool block hold: inner_state is not a port, so it stays
# out of the waveform even though the envelope is not one of ours.
"$MSIM" -keyfile Acme:acme-1=acme.pem v3.svp "$T/interop_tb.sv" -vcd w.vcd > log 2>&1 || fail "the -vcd run failed"
if grep -qF inner_state w.vcd; then fail "the trace names a signal the rights hide"; fi

# The same envelope with CR LF line ends: the signature is over the text with
# the carriage returns removed (5.8), so it must still verify.
sed 's/$/\r/' v3.svp > v3_crlf.svp
"$MSIM" -keyfile Acme:acme-1=acme.pem v3_crlf.svp "$T/interop_tb.sv" > log 2>&1 || fail "the CR LF envelope did not run"
want "tb: y=55"

# With no key for either tool block, msim says whose key it wants and shows
# nothing of the text.
"$MSIM" v3.svp "$T/interop_tb.sv" > log 2>&1 && fail "an envelope with no key should be an error"
want 'key_keyowner="Other Vendor"'
if grep -qF inner_state log; then fail "the error names the protected text"; fi

# ---- an IEEE 1800 clause 34 envelope, as older tools write them -----------
# PKCS#1 v1.5 key_block, AES-128-CBC with the IV in the first block, no
# key_public_key, and the encoding directives those tools emit.
"$OPENSSL" rand -out sk.bin 16
"$OPENSSL" pkeyutl -encrypt -pubin -inkey acme_pub.pem -pkeyopt rsa_padding_mode:pkcs1 -in sk.bin -out kb1.bin
"$OPENSSL" base64 -in kb1.bin -out kb1.b64
"$OPENSSL" rand -out iv1.bin 16
"$OPENSSL" enc -aes-128-cbc -K "$(hex sk.bin)" -iv "$(hex iv1.bin)" -in "$T/interop_ip.sv" -out ct1.bin
cat iv1.bin ct1.bin > data1.bin
"$OPENSSL" base64 -in data1.bin -out db1.b64
{
  echo '`pragma protect begin_protected'
  echo '`pragma protect encrypt_agent="other_vendor_protect", encrypt_agent_info="3.1"'
  echo '`pragma protect key_keyowner="Acme", key_keyname="acme-1", key_method="rsa"'
  printf '`pragma protect encoding=(enctype="base64", line_length=64, bytes=%s)\n' "$(wc -c < kb1.bin)"
  echo '`pragma protect key_block'
  cat kb1.b64
  echo '`pragma protect data_method="aes128-cbc"'
  printf '`pragma protect encoding=(enctype="base64", line_length=64, bytes=%s)\n' "$(wc -c < data1.bin)"
  echo '`pragma protect data_block'
  cat db1.b64
  echo '`pragma protect end_protected'
} > v1.svp
"$MSIM" -keyfile Acme:acme-1=acme.pem v1.svp "$T/interop_tb.sv" > log 2>&1 || fail "the clause 34 envelope did not run"
want "tb: y=55"
grep -qF "no digest_block" log || fail "no warning for a clause 34 data_block without a digest"

# ---- an IEEE 1735-2014 version 2 envelope, as AMD Vivado writes them --------
# The key_block holds the session key plus 1 (version - 1, 5.3.2); the HMAC
# in end_toolblock covers the tool block without its markup (7.4.3).
while :; do
  "$OPENSSL" rand -out sk2.bin 16
  last=$(od -An -v -tu1 -j15 -N1 sk2.bin | tr -d ' ')
  [ "$last" -lt 255 ] && break
done
skh=$(hex sk2.bin)
salth=$(printf '%s%02x' "$(echo "$skh" | cut -c1-30)" $((last + 1)))
head -c 15 sk2.bin > salt2.bin
printf "\\$(printf '%03o' $((last + 1)))" >> salt2.bin
[ "$(hex salt2.bin)" = "$salth" ] || fail "salting the key in the shell"
"$OPENSSL" pkeyutl -encrypt -pubin -inkey acme_pub.pem -pkeyopt rsa_padding_mode:pkcs1 -in salt2.bin -out kb2.bin
"$OPENSSL" rand -out iv2.bin 16
"$OPENSSL" enc -aes-128-cbc -K "$skh" -iv "$(hex iv2.bin)" -in "$T/interop_ip.sv" -out ct2.bin
cat iv2.bin ct2.bin > data2.bin
{
  echo '`pragma protect begin_toolblock'
  echo '`pragma protect key_keyowner = "Acme", key_keyname = "acme-1", key_method = "rsa", rights_digest_method = "sha256"'
  printf '`pragma protect encoding = (enctype = "BASE64", line_length = 64, bytes = %s)\n' "$(wc -c < kb2.bin)"
  echo '`pragma protect key_block'
  "$OPENSSL" base64 -in kb2.bin
} > tb2.txt
sed -e 's/^`pragma protect //' -e '/^begin_toolblock$/d' tb2.txt > rights2.txt
mac=$("$OPENSSL" dgst -sha256 -mac HMAC -macopt "hexkey:$salth" -binary rights2.txt | "$OPENSSL" base64 -A)
{
  echo '`pragma protect begin_protected'
  echo '`pragma protect version = 2'
  echo '`pragma protect encrypt_agent = "other_vendor", encrypt_agent_info = "2014"'
  cat tb2.txt
  printf '`pragma protect end_toolblock = "%s"\n' "$mac"
  echo '`pragma protect data_method = "AES128-CBC"'
  printf '`pragma protect encoding = (enctype = "BASE64", line_length = 64, bytes = %s)\n' "$(wc -c < data2.bin)"
  echo '`pragma protect data_block'
  "$OPENSSL" base64 -in data2.bin
  echo '`pragma protect end_protected'
} > v2.svp
"$MSIM" -keyfile Acme:acme-1=acme.pem v2.svp "$T/interop_tb.sv" > log 2>&1 || fail "the version 2 envelope did not run"
want "tb: y=55"
sed 's/key_method = "rsa"/key_method = "rsa" /' v2.svp > v2_changed.svp
"$MSIM" -keyfile Acme:acme-1=acme.pem v2_changed.svp "$T/interop_tb.sv" > log 2>&1 && fail "a changed tool block should fail the digest"
want "end_toolblock digest does not match"

# ---- -compile with protected IP: compiled testbench, interpreted IP --------
# The processes of protected code stay in the interpreter and only the clear
# text is compiled (mixed mode), so the generated C++, its objects and the
# library msim builds hold nothing of the IP: no name, constant, memory value
# or string from it. Same version 3 recipe as above, one tool block.
"$OPENSSL" rand -out rootL.bin 64
RL=$(hex rootL.bin)
"$OPENSSL" rand -out ivL.bin 16
"$OPENSSL" enc -aes-256-cbc -K "$(printf %s "$RL" | cut -c1-64)" -iv "$(hex ivL.bin)" -in "$T/leak_ip.sv" -out ctL.bin
cat ivL.bin ctL.bin > dataL.bin
printf '\000' > ptL.bin
"$OPENSSL" rand $(( MODB - 65 )) >> ptL.bin
cat rootL.bin >> ptL.bin
"$OPENSSL" pkeyutl -encrypt -pubin -inkey acme_pub.pem -pkeyopt rsa_padding_mode:none -in ptL.bin -out kbL.bin
{
  echo '`pragma protect begin_protected'
  echo '`pragma protect version=3'
  echo '`pragma protect encrypt_agent="other_vendor_protect", encrypt_agent_info="4.2"'
  echo '`pragma protect data_method="aes256-cbc-hmac-sha512"'
  echo '`pragma protect begin_toolblock'
  echo '`pragma protect key_keyowner="Acme", key_keyname="acme-1"'
  echo '`pragma protect key_method="rsa_no_padding"'
  echo '`pragma protect key_block'
  "$OPENSSL" base64 -in kbL.bin
  echo '`pragma protect end_toolblock'
  echo '`pragma protect data_block'
  "$OPENSSL" base64 -in dataL.bin
  printf '`pragma protect end_protected'
} > bodyL.txt
"$OPENSSL" dgst -sha512 -mac HMAC -macopt hexkey:"$(printf %s "$RL" | cut -c65-128)" -binary -out sigL.bin bodyL.txt
{ cat bodyL.txt; printf '="%s"\n' "$("$OPENSSL" base64 -A -in sigL.bin)"; } > leak.svp
"$MSIM" "$T/leak_ip.sv" "$T/leak_tb.sv" > plainL.log 2>&1 || { cp plainL.log log; fail "the plain leak design failed"; }
expect=$(grep "leak_tb:" plainL.log) || { cp plainL.log log; fail "the plain leak design printed nothing"; }
rm -rf cbuild
"$MSIM" -compile -o cbuild -keyfile Acme:acme-1=acme.pem leak.svp "$T/leak_tb.sv" > log 2>&1 || fail "-compile with protected IP failed"
want "$expect"
if grep -qF "using the interpreter" log; then fail "-compile fell back to the interpreter for the whole design"; fi
[ -d cbuild ] && [ -n "$(ls -A cbuild)" ] || fail "-compile wrote no build directory"
# Text and binaries alike: strings(1) is not everywhere, so grep -a.
for s in zq_leak_ip zq_secret ZQ_SECRET_STRING_7731 c0ffee42 3237998146 deadb0b1 3735924913 0badf00d 195948557 \
         5ec2e7a1 1589831585 7a11f0e5 2047996133 6d3a91c5 1832554949 13579bdf 324508639; do
  if grep -rqai -- "$s" cbuild; then
    grep -rlai -- "$s" cbuild > log
    fail "the -compile build directory holds '$s' from the protected IP"
  fi
done

echo "ok    msim opens IEEE 1735 and clause 34 envelopes it did not make"
