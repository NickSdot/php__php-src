"""Apply an operator's UTC month cutoffs to a private Census receiver database."""

import argparse
import json
from pathlib import Path
import re
import sqlite3
import time

from receiver import database_connection, ensure_retention_limit, private_database, utc_period


def validate_cutoff(period, now):
    if not re.fullmatch(r"(?!0000)[0-9]{4}-(0[1-9]|1[0-2])", period) or period > utc_period(now):
        raise ValueError("Use a UTC month through the current month in YYYY-MM form")


def erase_payloads(directory, through_month, clock=time.time):
    """Remove current or past report bodies while preserving the accepted slots."""
    path = private_database(directory, create=False)
    with database_connection(path, write=True, erase=True) as database:
        validate_cutoff(through_month, clock())
        # An admitted report is a nonempty JSON object. The empty value marks erased content.
        erased = database.execute("UPDATE accepted SET report = '' WHERE period <= ? AND report <> ''",
                                  (through_month,)).rowcount
    return {"through_month": through_month, "payloads_erased": erased}


def prune_closed_months(directory, before_month, clock=time.time):
    """Remove closed slots and prevent a clock rollback from reopening them."""
    path = private_database(directory, create=False)
    with database_connection(path, write=True, erase=True) as database:
        validate_cutoff(before_month, clock())
        ensure_retention_limit(database)
        slots = database.execute("DELETE FROM accepted WHERE period < ?", (before_month,)).rowcount
        leases = database.execute("DELETE FROM leases WHERE period < ?", (before_month,)).rowcount
        database.execute("""
            INSERT INTO retention_limit (singleton, first_period) VALUES (1, ?)
            ON CONFLICT (singleton) DO UPDATE SET first_period = MAX(first_period, excluded.first_period)
        """, (before_month,))
    return {"before_month": before_month, "slots_removed": slots, "leases_removed": leases}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--state-directory", type=Path, required=True, help="Existing private Census state directory")
    actions = parser.add_subparsers(dest="action", required=True)
    erase = actions.add_parser("erase-payloads", help="Erase report bodies through a UTC month and keep their receipts")
    erase.add_argument("--through-month", required=True, metavar="YYYY-MM")
    prune = actions.add_parser("prune-closed-months", help="Remove accepted slots and leases before a UTC month")
    prune.add_argument("--before-month", required=True, metavar="YYYY-MM")
    args = parser.parse_args()
    try:
        if args.action == "erase-payloads":
            result = erase_payloads(args.state_directory, args.through_month)
        else:
            result = prune_closed_months(args.state_directory, args.before_month)
    except ValueError as error:
        parser.error(str(error))
    except (OSError, sqlite3.Error):
        parser.exit(1, "Census receiver retention could not update the private database.\n")
    print(json.dumps(result))


if __name__ == "__main__":
    main()
