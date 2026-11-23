"""Quick PC-side test client for the SL Transport API."""

import sys
import time
import unicodedata

import requests


SITES_URL = "https://transport.integration.sl.se/v1/sites?expand=true"
DEPARTURES_URL = "https://transport.integration.sl.se/v1/sites/{}/departures"

# Change this to another station after finding its ID with `search`.
SITE_ID = 9185  # Skogskyrkogården
POLL_INTERVAL = 15
DISPLAY_COUNT = 2
CACHE_COUNT = 2


def normalized_text(value):
	"""Normalize case and accents for user-friendly station searches."""
	decomposed = unicodedata.normalize("NFKD", value)
	return "".join(character for character in decomposed if not unicodedata.combining(character)).casefold()


def find_site(session, name):
	"""Print site IDs for stations whose names contain name."""
	response = session.get(SITES_URL, timeout=15)
	response.raise_for_status()
	sites = response.json()
	search_name = normalized_text(name)
	matches = [site for site in sites if search_name in normalized_text(site["name"])]

	if not matches:
		print(f'No stations matching "{name}" found.')
		return

	print(f'Stations matching "{name}":\n')
	for site in matches:
		print(f'{site["id"]:>6}  {site["name"]}')


def fetch_departures(session, site_id):
	"""Return departures for a site ID."""
	response = session.get(DEPARTURES_URL.format(site_id), timeout=10)
	response.raise_for_status()
	payload = response.json()
	return payload["departures"]


def print_departure_list(title, departures):
	"""Print a labelled list of departures."""
	print(f"--- {title} ({len(departures)}) ---\n")
	for departure in departures:
		line = departure["line"]
		print(
			f"[{line['transport_mode']:<5} {line['designation']:<4}] "
			f"dir {departure['direction_code']} "
			f"({departure['direction']:<20}) -> "
			f"{departure['destination']:<25} {departure['display']}"
		)


def print_departures(departures, seconds_until_update):
	"""Print visible and cached metro departures with the refresh timer."""
	metro_departures = [
		departure
		for departure in departures
		if departure["line"]["transport_mode"] == "METRO"
	]
	visible_departures = metro_departures[:DISPLAY_COUNT]
	cached_departures = metro_departures[DISPLAY_COUNT:DISPLAY_COUNT + CACHE_COUNT]
	print_departure_list("Tunnelbana departures", visible_departures)
	print_departure_list("Cached departures", cached_departures)
	print(f"\nNext update in {seconds_until_update} seconds")
	return cached_departures


def main():
	"""Run the site search or departure lookup requested on the command line."""
	session = requests.Session()

	try:
		if len(sys.argv) > 1 and sys.argv[1].casefold() == "search":
			name = " ".join(sys.argv[2:]).strip()
			if not name:
				print("Usage: python sl_test.py search <station name>")
				return 2
			find_site(session, name)
		else:
			while True:
				departures = fetch_departures(session, SITE_ID)
				for seconds_until_update in range(POLL_INTERVAL, 0, -1):
					print("\033[2J\033[H", end="")
					cached_departures = print_departures(departures, seconds_until_update)
					time.sleep(1)
	except KeyboardInterrupt:
		print("\nStopped.")
		return 0
	except requests.RequestException as error:
		print(f"SL API request failed: {error}", file=sys.stderr)
		return 1
	except (KeyError, TypeError, ValueError) as error:
		print(f"Unexpected SL API response: {error}", file=sys.stderr)
		return 1

	return 0


if __name__ == "__main__":
	raise SystemExit(main())
