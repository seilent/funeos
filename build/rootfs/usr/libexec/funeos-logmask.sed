s/[0-9A-Fa-f][0-9A-Fa-f]\(:[0-9A-Fa-f][0-9A-Fa-f]\)\{5\}/xx:xx:xx:xx:xx:xx/g
s/xx:xx:xx:xx:[0-9A-Fa-f][0-9A-Fa-f]:[0-9A-Fa-f][0-9A-Fa-f]/xx:xx:xx:xx:xx:xx/g
s/[0-9A-Fa-f][0-9A-Fa-f]\(_[0-9A-Fa-f][0-9A-Fa-f]\)\{5\}/xx_xx_xx_xx_xx_xx/g
s/xx_xx_xx_xx_[0-9A-Fa-f][0-9A-Fa-f]_[0-9A-Fa-f][0-9A-Fa-f]/xx_xx_xx_xx_xx_xx/g
s/\([0-9A-Fa-f]*:\)[0-9A-Fa-f:]*[Ff][Ff]:[Ff][Ee][0-9A-Fa-f][0-9A-Fa-f]:[0-9A-Fa-f][0-9A-Fa-f]*/\1xxxx/g
s/phone:[0-9A-Fa-fx]\{8\}[0-9A-Fa-f]\{4\}/phone:xxxxxxxxxxxx/g
s/eq-ear\/[0-9A-Fa-fx]\{8\}[0-9A-Fa-f]\{4\}/eq-ear\/xxxxxxxxxxxx/g
s/\(Received [A-Za-z ]*: [0-9A-Fa-fx:]* "\).*\(" freq [0-9]\)/\1xx\2/
s/\(: Connecting to \).*\( [0-9A-Fa-fx:]* rssi: \)/\1xx\2/
s/\(Send Probe req on freq [0-9]* \).*/\1xx/
s/\(cm_id 0x[0-9a-f]*: Connect scan for \).*/\1xx/
s/\(Ignore Previous connecton to \).*\( ([0-9A-Fa-fx:]*)\)/\1xx\2/
s/\(joined in BSS network "\).*"/\1xx"/
s/\(: scan  for  \).*\( size =\)/\1xx\2/
s/\(: scan for \).*\( size=\)/\1xx\2/
s/\([^Bb_m]SSID (\).*/\1xx/
s/\(specific SSID scan \).*/\1xx/
s/\(SSID number [0-9]*: \).*/\1xx/
s/\(PNO [a-z ]*not valid \).*/\1xx/
s/\(PNO data len [0-9]* data \).*/\1xx/
s/\(PNO len [0-9]* ssid \).*\(auth [0-9]\)/\1xx\2/
s/\(Incorrect cmd \).*/\1xx/
s/\(Sessionid [0-9]* ssid \).*\( subtype [0-9]\)/\1xx\2/
s/\(for SSID \).*\( on channel\)/\1xx\2/
s/\(Beacon with ssid \).*\( Ch [0-9]\)/\1xx\2/
s/\( SSID \).*\(, CH in ProbeRsp\)/\1xx\2/
s/\(Filtering for SSID \).*\( from scan\)/\1xx\2/
s/\(hitelist: \).*/\1xx/
s/\(network was found: \).*\( with rssi\)/\1xx\2/
s/\(S[Ss][Ss][Ii][Dd] \).*/\1xx/
s/\(Specific SSID.\).*/\1xx/
s/\(Remove SSID.\).*/\1xx/
s/\([Ss][Ss][Ii][Dd] "\).*"/\1xx"/
s/\(ssid <\).*>/\1xx>/
s/\(SSID is \).*/\1xx/
s/\(SSID \).*\( idx [0-9]* rssi thresh\)/\1xx\2/
s/\(SSID :\).*\(  Channel :\)/\1xx\2/
s/\(SSID=\).*\(, length=\)/\1xx\2/
s/\(ssid - \).*\( bssid \)/\1xx\2/
s/\(AVRCP: failed to create uinput for \).*\(: [^:]*\)$/\1xx\2/
s/\(SSID '\).*'/\1xx'/
s/\(SSID='\).*'/\1xx'/
s/\(ssid="\).*"/\1xx"/
s/\(Invalid passphrase length [0-9]* (expected: 8\.\.63) '\).*/\1xx'./
s/\(Invalid PSK '\).*/\1xx'./
s/\(failed to parse [^ ]* '\).*/\1xx'./
s/\(Invalid SSID line '\).*/\1xx'./
s/\(invalid quotation '\).*/\1xx'./
s/\(Invalid configuration line '\).*/\1xx'./
s/\(needed for SSID \).*/\1xx/
s/\([^Bb_][Ss][Ss][Ii][Dd] *[:=] *\).*/\1xx/
s/\([^Bb_][Ss][Ss][Ii][Dd].[0-9]*. *[:=] *\).*/\1xx/
s/\([^Bb_][Ss][Ss][Ii][Dd] \).*\( auth \)/\1xx\2/
s/\([^Bb_][Ss][Ss][Ii][Dd] is \).*/\1xx/
s/\([^Bb_][Ss][Ss][Ii][Dd] \).*\( cache_id\)/\1xx\2/
s/\(ssid wrong(Rcvd: \).*/\1xx/
s/\(vdev_id [0-9]* ssid \).*/\1xx/
s/\(:  SSID \).*/\1xx/
s/\([^Bb_]with ssid \).*\( Ch freq\)/\1xx\2/
s/\([^Bb_]SSID [0-9][0-9]*: \).*/\1xx/
s/\([^0-9A-Za-z_:.,-] SSID \).*/\1xx/
s/^\(Name=\).*/\1xx/
s/^\(Key=\).*/\1xx/
s/\(psk=\).*/\1xx/
s/\(settings devName \).*/\1xx/
s/\(web [a-z0-9 ]*from \)[0-9]*\.[0-9]*\.[0-9]*\.[0-9]*/\1xx/
s/\(serialno=\)[^ ]*/\1xx/g
s/\(boot_serial=\)[^ ]*/\1xx/g
s/\(bt_mac=\)[^ ]*/\1xx/g
s/\(sn_no=\)[^ ]*/\1xx/g
s/\(SerialNumber: *\).*/\1xx/
