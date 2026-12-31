# Browser, network and time

## Browser

Enable Wi-Fi on the Tab5, join the same network and open the IP address shown
on its status bar. The browser mirrors the operating pages and provides
settings, text entry, logging and help. Its Help menu and Contents serve this
same KX3 guide directly from the Tab5; internet access is not required.

The waterfall uses paced updates and the latest available spectrum frame.
Browser audio and the visual stream are separate. More browser traffic can
still affect display smoothness or listening quality; do not treat a good
connection as proof that those issues are resolved.

**Refuse TX from off-network** is on by default. You can find it under
**Server mode** on the Tab5 or **Settings → Station** in the browser.
Upgrades keep your saved choice. If you have never saved a choice, the
Tab5 now rejects web transmit requests from outside its local subnet.

Receive and stop commands still work. The web API has no password. Any
device on the same subnet can still request transmission. A router or
proxy that replaces the caller’s address with a local one can also pass
the check.

## Browser connection problems

Check that Wi-Fi is enabled and that the displayed IP belongs to the network
your browser is using. A saved Wi-Fi OFF setting survives a restart. If the
page is stale after a firmware update, reload it. Closing extra browser tabs
can reduce traffic. A USB cable to the Mac is not required for Wi-Fi viewing.

## Time

Check the Tab5 clock before operating digital modes. Network time (NTP)
and an attached GPS receiver can set the clock automatically.

In the FT8 or FT4 clock window, tap **SS** to switch between signal timing
and the Tab5 clock. The clock view shows NTP when network time is active.
**Save** applies the measured correction in the signal view. In the clock
view, Save keeps the running time. To set UTC manually from either view,
edit **HH** or **MM** and tap **Save**. To zero the seconds, hold **SS**
and release at the minute. This takes effect immediately.

## SelfSpotter

SelfSpotter shows reports from other receivers, not a local RF measurement.
It needs network access, a correctly configured callsign and matching reports.
An empty map can mean no reports are available yet; it does not prove that
the transmitter or receiver is broken. Live spot labels likewise describe
reported stations, which may not be audible at your location.
