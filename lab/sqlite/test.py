import pathlib
import sqlite3
import subprocess
import struct


root = pathlib.Path(__file__).parent
subprocess.run(["make", "-C", str(root)], check=True)
library = next(root.glob("bebopsqlite.*"))

# struct Home { city: string; }
# message Person { name(1): string; home(2): Home; }
descriptor = bytes.fromhex(
    "380100000101000100000001000000300100001d010000030100150000000b0000000f"
    "00000073716c6974652e626f7000e80300000200000002010000670000004c00000005"
    "01001701000001000000060000000b0000000c00000002486f6d6500486f6d65000031"
    "00000002010003000000300000000100000028000000150000000301000d0000000500"
    "0000110000006369747900010000000101000100000010000000000080000000050100"
    "1702000001000000080000000f0000001000000003506572736f6e00506572736f6e00"
    "006500000001010001000000020000005900000028000000150000000301000d000000"
    "05000000110000006e616d6500010000000101000100000010010000001e0000000301"
    "000d000000050000001a000000686f6d65000600000002010041000000010000001748"
    "6f6d650002000000"
)


def boundaries(fields):
    ends = []
    size = 0
    for field in fields:
        size += len(field)
        ends.append(size)
    return struct.pack("<I", size) + b"".join(
        struct.pack("<I", end) for end in ends[:-1]
    ) + b"".join(fields)


def message(fields):
    tags = sorted(fields)
    blocks = [0] * 8
    for tag in tags:
        block, bit = divmod(tag - 1, 32)
        blocks[block] |= 1 << bit
    mask = sum(1 << index for index, value in enumerate(blocks) if value)
    directory = bytearray((len(tags), mask))
    rank = 0
    for value in blocks:
        if value:
            directory += struct.pack("<BI", rank, value)
            rank += value.bit_count()
    payload = boundaries([fields[tag] for tag in tags])
    return payload[:4] + directory + payload[4:]


db = sqlite3.connect(":memory:")
db.enable_load_extension(True)
db.load_extension(str(library))
db.enable_load_extension(False)

functions = {
    row[0]
    for row in db.execute(
        "SELECT name FROM pragma_function_list WHERE name LIKE 'bebop_%'"
    )
}
expected = {
    "bebop_type", "bebop_pack", "bebop_raw", "bebop_spec", "bebop_typeof",
    "bebop_extract", "bebop_get", "bebop_kind", "bebop_exists", "bebop_length",
    "bebop_valid", "bebop_error", "bebop_branch", "bebop_enum_name",
    "bebop_map_get", "bebop_map_has", "bebop_from_json", "bebop_to_json",
    "bebop_set", "bebop_insert", "bebop_replace", "bebop_remove", "bebop_append",
    "bebop_map_set", "bebop_map_remove", "bebop_group_array", "bebop_group_map",
}
assert expected <= functions
assert db.execute("SELECT bebop_valid(NULL), bebop_error(NULL)").fetchone() == (None, None)
assert db.execute("SELECT bebop_extract(NULL, '$.name')").fetchone() == (None,)
assert db.execute("SELECT bebop_exists(NULL, '$.name')").fetchone() == (None,)
assert db.execute("SELECT bebop_valid(?)", (b"not a Bebop value",)).fetchone() == (0,)

spec = db.execute("SELECT bebop_type(?, 'Person')", (descriptor,)).fetchone()[0]
wire = message({1: b"Andrew\x00", 2: boundaries([b"Tokyo\x00"])})
value = db.execute("SELECT bebop_pack(?, ?)", (wire, spec)).fetchone()[0]
assert db.execute("SELECT bebop_extract(?, '$.name')", (value,)).fetchone() == ("Andrew",)
assert db.execute("SELECT bebop_extract(?, '$.home.city')", (value,)).fetchone() == ("Tokyo",)
updated = db.execute("SELECT bebop_set(?, '$.home.city', 'Osaka')", (value,)).fetchone()[0]
assert db.execute("SELECT bebop_extract(?, '$.home.city')", (updated,)).fetchone() == ("Osaka",)
assert db.execute("SELECT bebop_raw(?)", (value,)).fetchone()[0] == wire
assert db.execute("SELECT count(*) FROM bebop_each(?)", (value,)).fetchone() == (2,)
assert db.execute("SELECT count(*) FROM bebop_tree(?)", (value,)).fetchone() == (4,)

for table in ("bebop_each", "bebop_tree"):
    assert db.execute(f"SELECT count(*) FROM {table}(NULL)").fetchone() == (0,)

try:
    db.execute("SELECT bebop_extract(?, '$.name')", (b"not a Bebop value",)).fetchone()
except sqlite3.DatabaseError:
    pass
else:
    raise AssertionError("malformed typed value was accepted")


array_spec, = db.execute("SELECT bebop_type(?, 'string[]')", (descriptor,)).fetchone()
array, = db.execute("SELECT bebop_from_json(?, ?)", ('["a","longer",""]', array_spec)).fetchone()
assert db.execute("SELECT bebop_extract(?, '$[1]')", (array,)).fetchone() == ("longer",)
array, = db.execute("SELECT bebop_set(?, '$[1]', 'middle')", (array,)).fetchone()
assert db.execute("SELECT bebop_to_json(?)", (array,)).fetchone() == ('["a","middle",""]',)
array, = db.execute("SELECT bebop_insert(?, '$[1]', 'inserted')", (array,)).fetchone()
array, = db.execute("SELECT bebop_remove(?, '$[2]')", (array,)).fetchone()
assert db.execute("SELECT bebop_to_json(?)", (array,)).fetchone() == ('["a","inserted",""]',)
grouped, = db.execute(
    "WITH rows(value) AS (VALUES ('a'), ('b')) SELECT bebop_group_array(value, ?) FROM rows",
    (array_spec,),
).fetchone()
assert db.execute("SELECT bebop_to_json(?)", (grouped,)).fetchone() == ('["a","b"]',)

map_spec, = db.execute("SELECT bebop_type(?, 'map[int16,string]')", (descriptor,)).fetchone()
mapping, = db.execute(
    "SELECT bebop_from_json(?, ?)", ('[[2,"two"],[-3,"minus"]]', map_spec)
).fetchone()
assert db.execute("SELECT bebop_to_json(?)", (mapping,)).fetchone() == ('[[-3,"minus"],[2,"two"]]',)
assert db.execute("SELECT bebop_map_get(?, -3)", (mapping,)).fetchone() == ("minus",)
mapping, = db.execute("SELECT bebop_map_set(?, 1, 'one')", (mapping,)).fetchone()
mapping, = db.execute("SELECT bebop_map_remove(?, 2)", (mapping,)).fetchone()
assert db.execute("SELECT bebop_to_json(?)", (mapping,)).fetchone() == ('[[-3,"minus"],[1,"one"]]',)
grouped, = db.execute(
    "WITH rows(key, value) AS (VALUES (3, 'c'), (1, 'a')) SELECT bebop_group_map(key, value, ?) FROM rows",
    (map_spec,),
).fetchone()
assert db.execute("SELECT bebop_to_json(?)", (grouped,)).fetchone() == ('[[1,"a"],[3,"c"]]',)

try:
    db.execute("SELECT bebop_from_json(?, ?)", ('[[2,"one"],[2,"two"]]', map_spec)).fetchone()
except sqlite3.DatabaseError:
    pass
else:
    raise AssertionError("duplicate map keys were accepted")

print("PASS: SQLite wire, mutation, aggregate, and malformed-value checks")
