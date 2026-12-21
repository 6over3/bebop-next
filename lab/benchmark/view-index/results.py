import csv
from collections import defaultdict
from pathlib import Path
from statistics import median
from sys import argv


def report(directory: Path, trials: int) -> None:
    runtimes = {"C": "c", "C++": "cpp", "Swift": "swift", "TypeScript": "ts"}
    cases = [line.split("\t")[1] for line in (directory / "data/cases.tsv").read_text().splitlines()]
    sizes = {}
    pairs = directory / "pairs"
    for fixture in cases:
        for extension in ("payload", "index"):
            payloads = [(pairs / f"{runtime}-{fixture}.{extension}").read_bytes() for runtime in runtimes.values()]
            assert all(value == payloads[0] for value in payloads), (fixture, extension)
            sizes[fixture, extension] = len(payloads[0])

    runs = defaultdict(list)
    observations = []
    checksums: dict[tuple[str, str], set[tuple[int, int]]] = defaultdict(set)
    fields = ["runtime", "fixture", "layout", "operation", "ns", "work_per_loop", "checksum"]
    for trial in range(1, trials + 1):
        with (directory / f"trial-{trial}.csv").open() as source:
            for row in csv.DictReader(source, fields):
                key = tuple(row[field] for field in fields[:4])
                runs[key].append(float(row["ns"]))
                observations.append((trial, *(row[field] for field in fields)))
                fixture, operation = row["fixture"], row["operation"]
                checksums[fixture, operation].add((int(row["work_per_loop"]), int(row["checksum"])))

    assert all(len(values) == 1 for values in checksums.values()), checksums
    operations = {(fixture, operation) for fixture, operation in checksums}
    for fixture, operation in operations:
        for runtime in runtimes:
            if operation == "open trusted":
                layouts = ("indexed", "hash")
            elif operation.startswith("encode") or operation == "decode owning":
                layouts = ("plain", "indexed")
            else:
                layouts = ("plain", "indexed", "hash", "hash-plain")
            for layout in layouts:
                assert len(runs[runtime, fixture, layout, operation]) == trials

    with (directory / "trials.csv").open("w", newline="") as output:
        writer = csv.writer(output)
        writer.writerow(["trial", *fields])
        writer.writerows(observations)

    with (directory / "medians.csv").open("w", newline="") as output:
        writer = csv.writer(output)
        writer.writerow(fields[:4] + ["payload_bytes", "index_bytes", "trials", "ns", "work_per_loop",
                                      "checksum", "min_ns", "max_ns"])
        for key, values in sorted(runs.items()):
            _, fixture, layout, operation = key
            work, checksum = next(iter(checksums[fixture, operation]))
            index_bytes = sizes[fixture, "index"] if layout in ("indexed", "hash") else 0
            writer.writerow((*key, sizes[fixture, "payload"], index_bytes, len(values),
                             median(values), work, checksum, min(values), max(values)))
    print(f"{len(cases)} fixtures, {len(runs)} measurements, {trials} process runs. Indexed pairs and read checksums match.")


if __name__ == "__main__":
    report(Path(argv[1]), int(argv[2]))
