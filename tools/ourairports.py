"""Builds ECStrips_Airports.txt (shipped next to the plugin DLL) from OurAirports
(https://ourairports.com/data/, public domain): ICAO <tab> city <tab> airport name <tab> country,
UTF-8, one line per airport that has a four-letter ICAO code.

Given OpenFlights' airlines.dat (https://openflights.org/data, ODbL), it also adds one line per
airline: AIRLINE <tab> ICAO <tab> name <tab> telephony, for the spoken callsign in the info popup.

    python tools/ourairports.py airports.csv countries.csv ECStrips_Airports.txt [airlines.dat]
"""
import csv
import re
import sys

ICAO = re.compile(r"^[A-Z]{4}$")


def clean(s):
    return " ".join((s or "").replace("\t", " ").split())


def airlines(dat):
    best = {}
    with open(dat, encoding="utf-8", newline="") as f:
        for row in csv.reader(f):
            if len(row) < 8:
                continue
            icao, name, tel, active = row[4].strip().upper(), clean(row[1]), clean(row[5]).upper(), row[7] == "Y"
            if not re.match(r"^[A-Z]{3}$", icao) or not tel or tel == "\\N":
                continue
            if icao not in best or (active and not best[icao][2]):
                best[icao] = (name, tel, active)
    return best


def main(airports_csv, countries_csv, out_txt, airlines_dat=None):
    countries = {}
    with open(countries_csv, encoding="utf-8", newline="") as f:
        for row in csv.DictReader(f):
            countries[row["code"]] = clean(row["name"])
    rank = {"large_airport": 0, "medium_airport": 1, "small_airport": 2, "seaplane_base": 3, "heliport": 4}
    best = {}
    with open(airports_csv, encoding="utf-8", newline="") as f:
        for row in csv.DictReader(f):
            if row.get("type") == "closed":
                continue
            code = ""
            for key in ("icao_code", "gps_code", "ident"):
                v = (row.get(key) or "").strip().upper()
                if ICAO.match(v):
                    code = v
                    break
            if not code:
                continue
            entry = (rank.get(row.get("type"), 5), clean(row.get("municipality")), clean(row.get("name")),
                     countries.get(row.get("iso_country"), row.get("iso_country") or ""))
            if code not in best or entry[0] < best[code][0]:
                best[code] = entry
    with open(out_txt, "w", encoding="utf-8", newline="\n") as f:
        f.write("; ICAO\tcity\tairport\tcountry - from OurAirports (public domain)\n")
        for code in sorted(best):
            _, city, name, country = best[code]
            f.write(f"{code}\t{city}\t{name}\t{country}\n")
        al = airlines(airlines_dat) if airlines_dat else {}
        if al:
            f.write("; AIRLINE\tICAO\tname\ttelephony - from OpenFlights (ODbL)\n")
        for code in sorted(al):
            name, tel, _ = al[code]
            f.write(f"AIRLINE\t{code}\t{name}\t{tel}\n")
    print(f"{len(best)} airports and {len(al)} airlines written to {out_txt}")


if __name__ == "__main__":
    main(*sys.argv[1:5])
