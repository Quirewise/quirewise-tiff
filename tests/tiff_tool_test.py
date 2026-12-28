"""End-to-end checks for the tifftool command line front end."""

import os
import subprocess
import sys
import tempfile


def run(args):
    return subprocess.run(args, capture_output=True, text=True)


def main():
    if len(sys.argv) != 3:
        print("usage: tiff_tool_test.py <tifftool> <data-dir>", file=sys.stderr)
        return 2
    tool = sys.argv[1]
    data = sys.argv[2]
    ci = os.path.join(data, "ci", "image")
    refs = os.path.join(data, "refs")
    extra = os.path.join(data, "extra")
    failures = 0

    def check(condition, label):
        nonlocal failures
        if not condition:
            failures += 1
            print("FAIL:", label, file=sys.stderr)

    # version / abi
    r = run([tool, "version"])
    check(r.returncode == 0 and "0.10.1" in r.stdout and "abi 1" in r.stdout,
          "version output: " + r.stdout.strip())

    # probe
    r = run([tool, "probe", os.path.join(ci, "tiff_g4_64x48.tif")])
    check(r.returncode == 0 and r.stdout.strip() == "tiff", "probe tiff")
    with tempfile.TemporaryDirectory() as tmp:
        junk = os.path.join(tmp, "junk.bin")
        with open(junk, "wb") as handle:
            handle.write(b"not a tiff at all")
        r = run([tool, "probe", junk])
        check(r.returncode == 1 and r.stdout.strip() == "not-tiff",
              "probe non-tiff")
        r = run([tool, "probe", os.path.join(tmp, "missing.tif")])
        check(r.returncode == 8, "probe missing file")

        # info multipage
        r = run([tool, "info", os.path.join(ci, "tiff_multipage_24x16.tif")])
        check(r.returncode == 0 and "pages=2" in r.stdout, "info pages=2")
        check(r.stdout.count("page ") == 2, "info lists two pages")

        # decode G4 and compare with the reference
        out = os.path.join(tmp, "g4.raw")
        r = run([tool, "decode", os.path.join(ci, "tiff_g3_64x48.tif"), "0",
                 out])
        check(r.returncode == 0 and "gray8" in r.stdout, "decode g3")
        raw = open(out, "rb").read()
        reference = open(os.path.join(refs, "tiff_g3_64x48.tif.rgb24"),
                         "rb").read()
        expanded = b"".join(bytes((v, v, v)) for v in raw)
        check(expanded == reference, "g3 decode pixels")

        # decode orientation 6 (upright 16x24)
        out = os.path.join(tmp, "orient6.raw")
        r = run([tool, "decode", os.path.join(ci, "tiff_orient6_24x16.tif"),
                 "0", out])
        check(r.returncode == 0 and "16x24" in r.stdout, "decode orient6")
        raw = open(out, "rb").read()
        reference = open(os.path.join(refs, "tiff_orient6_24x16.tif.rgb24"),
                         "rb").read()
        check(raw == reference, "orient6 pixels")

        # decode errors
        r = run([tool, "decode", os.path.join(ci, "tiff_g4_64x48.tif"), "5",
                 os.path.join(tmp, "x.raw")])
        check(r.returncode == 3, "out-of-range page exit 3")
        r = run([tool, "decode", junk, "0", os.path.join(tmp, "x.raw")])
        check(r.returncode == 4, "non-tiff decode exit 4")

        # encode single and multi-page, then decode back
        gray = os.path.join(tmp, "gray.raw")
        with open(gray, "wb") as handle:
            handle.write(bytes((0 if (x + y) % 3 == 0 else 255)
                               for y in range(12) for x in range(16)))
        tif = os.path.join(tmp, "out.tif")
        r = run([tool, "encode", tif, "--compression", "g4", "--page", gray,
                 "16", "12", "gray8"])
        check(r.returncode == 0, "encode g4: " + r.stderr.strip())
        out = os.path.join(tmp, "g4.out.raw")
        r = run([tool, "decode", tif, "0", out])
        check(r.returncode == 0 and "gray8" in r.stdout, "decode encoded g4")
        check(open(out, "rb").read() == open(gray, "rb").read(),
              "encoded g4 pixels")

        page0 = os.path.join(tmp, "p0.raw")
        page1 = os.path.join(tmp, "p1.raw")
        with open(page0, "wb") as handle:
            handle.write(bytes(value for y in range(8) for x in range(12)
                               for value in ((x * 7 + y * 3) % 256,
                                             (x * 5 + y * 11) % 256,
                                             (x * 13 + y * 7) % 256)))
        with open(page1, "wb") as handle:
            handle.write(bytes(((x * 5 + y * 11) % 256)
                               for y in range(6) for x in range(10)))
        tif2 = os.path.join(tmp, "multi.tif")
        r = run([tool, "encode", tif2, "--compression", "lzw", "--page", page0,
                 "12", "8", "rgb24", "--page", page1, "10", "6", "gray8"])
        check(r.returncode == 0, "encode multipage: " + r.stderr.strip())
        r = run([tool, "info", tif2])
        check(r.returncode == 0 and "pages=2" in r.stdout, "encoded pages=2")
        out0 = os.path.join(tmp, "m0.raw")
        out1 = os.path.join(tmp, "m1.raw")
        r0 = run([tool, "decode", tif2, "0", out0])
        r1 = run([tool, "decode", tif2, "1", out1])
        check(r0.returncode == 0 and r1.returncode == 0, "decode multipage")
        check(open(out0, "rb").read() == open(page0, "rb").read(),
              "multipage page 0 pixels")
        check(open(out1, "rb").read() == open(page1, "rb").read(),
              "multipage page 1 pixels")

        # encode usage errors
        r = run([tool, "encode", os.path.join(tmp, "bad.tif"), "--tile", "8"])
        check(r.returncode == 2, "incomplete --tile is usage error")
        r = run([tool, "decode", os.path.join(extra, "jpeg_compressed_8x8.tif"),
                 "0", os.path.join(tmp, "jpeg.raw")])
        check(r.returncode == 0, "decode JPEG-table TIFF")

    if failures:
        print("tiff_tool_test: %d failure(s)" % failures, file=sys.stderr)
        return 1
    print("tiff_tool_test: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
