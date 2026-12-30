"""In-memory SQLite: bulk load, analytics, small statements and a large fetch."""

import sqlite3

customers = 20000
products = 1000
orders = 200000
lookups = 30000
updates = 30000

db = sqlite3.connect(":memory:", isolation_level=None)
db.row_factory = sqlite3.Row


def insert_many(sql, rows):
    db.execute("BEGIN")
    db.executemany(sql, rows)
    db.execute("COMMIT")


db.execute("CREATE TABLE customers (id INTEGER PRIMARY KEY, name TEXT, region INTEGER)")
db.execute("CREATE TABLE products (id INTEGER PRIMARY KEY, category INTEGER, price INTEGER)")
db.execute("CREATE TABLE orders (id INTEGER PRIMARY KEY, customer_id INTEGER, product_id INTEGER, qty INTEGER, day INTEGER)")

rows = []
i = 1
while i <= customers:
    rows.append((i, "customer-" + str(i), i % 8))
    i = i + 1
insert_many("INSERT INTO customers VALUES (?, ?, ?)", rows)

rows = []
i = 1
while i <= products:
    rows.append((i, i % 25, 5 + (i * 37) % 500))
    i = i + 1
insert_many("INSERT INTO products VALUES (?, ?, ?)", rows)

rows = []
i = 1
while i <= orders:
    rows.append((i, 1 + (i * 7919) % customers, 1 + (i * 104729) % products, 1 + i % 9, i % 365))
    i = i + 1
insert_many("INSERT INTO orders VALUES (?, ?, ?, ?, ?)", rows)

db.execute("CREATE INDEX orders_customer ON orders (customer_id)")
db.execute("CREATE INDEX orders_product ON orders (product_id)")

# three-table join with aggregation
by_region = "SELECT c.region AS region, p.category AS category, SUM(o.qty * p.price) AS revenue FROM orders o JOIN customers c ON c.id = o.customer_id JOIN products p ON p.id = o.product_id GROUP BY c.region, p.category ORDER BY revenue DESC, region, category LIMIT 10"
for row in db.execute(by_region).fetchall():
    print(row["region"], row["category"], row["revenue"])

# best three customers of every region, ranked with a window function
top = "WITH spend AS (SELECT c.region AS region, c.id AS id, SUM(o.qty * p.price) AS total FROM orders o JOIN customers c ON c.id = o.customer_id JOIN products p ON p.id = o.product_id GROUP BY c.id), ranked AS (SELECT region, id, total, ROW_NUMBER() OVER (PARTITION BY region ORDER BY total DESC, id) AS place FROM spend) SELECT region, id, total FROM ranked WHERE place <= 3 ORDER BY region, place"
for row in db.execute(top).fetchall():
    print(row["region"], row["id"], row["total"])

# running total over time
running = "SELECT day, SUM(total) OVER (ORDER BY day) AS running FROM (SELECT day, SUM(qty) AS total FROM orders GROUP BY day) ORDER BY day DESC LIMIT 3"
for row in db.execute(running).fetchall():
    print(row["day"], row["running"])

# correlated subquery
print(db.execute("SELECT count(*) FROM orders o WHERE o.day < 10 AND o.qty > (SELECT AVG(qty) FROM orders WHERE product_id = o.product_id)").fetchone()[0])

# recursive CTE
print(db.execute("WITH RECURSIVE n(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM n WHERE x < 1000000) SELECT SUM(x % 7) FROM n").fetchone()[0])

# many small reads
lookup = "SELECT COALESCE(SUM(qty), 0) FROM orders WHERE customer_id = ?"
checksum = 0
i = 0
while i < lookups:
    checksum = checksum + db.execute(lookup, [1 + (i * 31) % customers]).fetchone()[0]
    i = i + 1
print(checksum)


# many small writes in one transaction
def restock():
    k = 0
    while k < updates:
        db.execute("UPDATE orders SET qty = qty + 1 WHERE id = ?", [1 + (k * 13) % orders])
        k = k + 1


db.execute("BEGIN")
restock()
db.execute("COMMIT")

# large result read by column name
total = 0
for row in db.execute("SELECT o.qty AS qty, p.price AS price FROM orders o JOIN products p ON p.id = o.product_id").fetchall():
    total = total + row["qty"] * row["price"]
print(total)

db.close()
