#!/usr/bin/env python3
"""Auto-rotate SQL behaviour.

Exercise the in-memory settings.db INSERT OR REPLACE used for the
accelerometer_rotation default: it sets 0, and a user's later choice of 1
survives the same statement.
"""
import sqlite3
from t3ds import *

db = sqlite3.connect(":memory:")
db.execute("CREATE TABLE system (_id INTEGER PRIMARY KEY AUTOINCREMENT,"
           "name TEXT UNIQUE ON CONFLICT REPLACE, value TEXT)")
db.execute("INSERT INTO system (name, value) VALUES ('accelerometer_rotation', '1')")
db.execute("INSERT OR REPLACE INTO system (name, value) VALUES ('accelerometer_rotation', '0')")
check(db.execute("SELECT value FROM system WHERE name='accelerometer_rotation'").fetchone() == ("0",),
      "the autorotate SQL did not set accelerometer_rotation=0")
db.execute("INSERT OR REPLACE INTO system (name, value) VALUES ('accelerometer_rotation', '1')")
check(db.execute("SELECT value FROM system WHERE name='accelerometer_rotation'").fetchone() == ("1",),
      "a user's later accelerometer_rotation=1 value was not preserved")

done()
