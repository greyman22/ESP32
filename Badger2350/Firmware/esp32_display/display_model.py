"""Shared 264x176 four-tone layout for device and emulator."""
import time
FONT = {'A': (14, 17, 17, 31, 17, 17, 17), 'B': (30, 17, 17, 30, 17, 17, 30), 'D': (30, 17, 17, 17, 17, 17, 30), 'E': (31, 16, 16, 30, 16, 16, 31), 'G': (14, 17, 16, 23, 17, 17, 15), 'I': (31, 4, 4, 4, 4, 4, 31), 'K': (17, 18, 20, 24, 20, 18, 17), 'L': (16, 16, 16, 16, 16, 16, 31), 'M': (17, 27, 21, 21, 17, 17, 17), 'N': (17, 25, 21, 19, 17, 17, 17), 'O': (14, 17, 17, 17, 17, 17, 14), 'P': (30, 17, 17, 30, 16, 16, 16), 'R': (30, 17, 17, 30, 20, 18, 17), 'S': (15, 16, 16, 14, 1, 1, 30), 'T': (31, 4, 4, 4, 4, 4, 4), 'U': (17, 17, 17, 17, 17, 17, 14), 'V': (17, 17, 17, 17, 17, 10, 4), 'W': (17, 17, 17, 21, 21, 21, 10), 'Y': (17, 17, 10, 4, 4, 4, 4), '0': (14, 17, 19, 21, 25, 17, 14), '1': (4, 12, 4, 4, 4, 4, 14), '2': (14, 17, 1, 2, 4, 8, 31), '3': (30, 1, 1, 14, 1, 1, 30), '5': (31, 16, 16, 30, 1, 1, 30), ' ': (0, 0, 0, 0, 0, 0, 0), ':': (0, 4, 4, 0, 4, 4, 0), 'C': (14, 17, 16, 16, 16, 17, 14), 'F': (31, 16, 16, 30, 16, 16, 16), 'H': (17, 17, 17, 31, 17, 17, 17), 'J': (7, 2, 2, 2, 18, 18, 12), 'Q': (14, 17, 17, 17, 21, 18, 13), 'X': (17, 17, 10, 4, 10, 17, 17), 'Z': (31, 1, 2, 4, 8, 16, 31), '4': (2, 6, 10, 18, 31, 2, 2), '6': (14, 16, 16, 30, 17, 17, 14), '7': (31, 1, 2, 4, 8, 8, 8), '8': (14, 17, 17, 14, 17, 17, 14), '9': (14, 17, 17, 15, 1, 1, 14), '%': (17, 2, 4, 8, 16, 17, 0), '-': (0, 0, 0, 31, 0, 0, 0), '+': (0, 4, 4, 31, 4, 4, 0), '.': (0, 0, 0, 0, 0, 4, 4), ',': (0, 0, 0, 0, 4, 4, 8)}

def number(value, lower, upper):
    if isinstance(value, (int, float)) and not isinstance(value, bool) and lower <= value <= upper:
        return value
    return None


def battery_values(data):
    if not isinstance(data, dict) or data.get("simulated"):
        raise ValueError("Not live battery data")
    soc = number(data.get("battery_soc"), 0, 100)
    watts = number(data.get("watts"), -99999, 99999)
    if soc is None and watts is None:
        raise ValueError("No battery readings")
    return soc, watts


def layout(status, readings=None):
    out = []
    def rect(x,y,w,h,grey=0):
        out.append((x,y,w,h,grey))
    def text(message,y,scale=1,grey=0):
        x = (264-(len(message)*6-1)*scale)//2
        for char in message:
            for i,bits in enumerate(FONT[char]):
                j=0
                while j<5:
                    if not bits & (1<<(4-j)):
                        j+=1
                        continue
                    start=j
                    while j<5 and bits & (1<<(4-j)):
                        j+=1
                    rect(x+start*scale,y+i*scale,(j-start)*scale,scale,grey)
            x+=6*scale
    rect(0,0,264,176,255)
    rect(0,0,264,26)
    text("ESP32 BATTERI",6,2,255)
    if readings is not None:
        soc,watts=readings
        text("LADDNINGSNIVA",36,2)
        text("--%" if soc is None else ("%.0f%%"%soc),56,5)
        rect(14,100,236,10)
        rect(15,101,234,8,255)
        if soc is not None:
            rect(15,101,int(234*soc/100),8,85)
        text("EFFEKT",119,2)
        text("-- W" if watts is None else ("%+.0f W"%watts),137,2)
    else:
        title={"connecting":"WIFI","fetching":"ESP32","wifi_error":"WIFI FEL","data_error":"ESP32 FEL"}.get(status,"TEST 02")
        text(title,47,3)
        subtitle={"connecting":"ANSLUTER","fetching":"HAMTAR DATA","wifi_error":"INGEN ANSLUTNING","data_error":"INGA BATTERIVARDEN"}.get(status,"VANTAR")
        text(subtitle,90,2)
    footer={"ok":"LIVE ESP32 - B UPPDATERA","stale":"GAMLA VARDEN - B FORSOK","connecting":"TEST 02","fetching":"TEST 02","wifi_error":"B FORSOK IGEN","data_error":"B FORSOK IGEN"}[status]
    text(footer,164,1)
    return out

# First home screen prototype: the future ESP32 API supplies every value,
# including the calculated house demand and daily price statistics.
HOME_SAMPLE = {
    "timestamp": 1798216200,  # 17:30 Stockholm (demo)
    "solar_w": 0, "grid_w": 650, "battery_w": -1200,
    "battery_soc": 74, "car_w": 0, "house_w": 1850,
    "solar_day_wh": 232, "grid_in_day_wh": 9500, "grid_out_day_wh": 300,
    "battery_in_day_wh": 1800, "battery_out_day_wh": 3200, "car_day_wh": 2400, "house_day_wh": 8432,
    "day_partial": [],
    "price_hourly": [42,35,28,30,34,48,72,110,132,110,83,60,55,49,58,80,112,154,139,112,91,72,56,45],
    "price_min": 28, "price_mean": 75, "price_max": 154,
}
HOME_FIELDS = ("solar_w", "grid_w", "battery_w", "battery_soc", "car_w", "house_w")
DAY_FIELDS = ("solar_day_wh", "grid_in_day_wh", "grid_out_day_wh", "battery_in_day_wh", "battery_out_day_wh", "car_day_wh", "house_day_wh")
EMPTY_HOME = {key: None for key in HOME_FIELDS+DAY_FIELDS}
EMPTY_HOME.update({"timestamp": None, "price_hourly": [None]*24, "price_min": None, "price_mean": None, "price_max": None, "price_partial": True, "day_partial": []})


def home_values(data):
    """Validate the live envelope, but accept each measurement independently."""
    if not isinstance(data, dict) or data.get("schema") != 1 or data.get("simulated") is not False:
        raise ValueError("Invalid live home payload")
    result = {"timestamp": number(data.get("timestamp"),1577836800,4102444799)}
    for key in HOME_FIELDS:
        result[key] = number(data.get(key), 0 if key in ("battery_soc", "car_w", "house_w") else -999999, 100 if key=="battery_soc" else 999999)
    for key in DAY_FIELDS:
        result[key] = number(data.get(key),0,1000000000)
    partial = data.get("day_partial",[])
    result["day_partial"] = [key for key in DAY_FIELDS if key in partial] if isinstance(partial,list) else []
    prices = data.get("price_hourly")
    hours = [None]*24
    if isinstance(prices,list) and len(prices)<=24:
        for i,v in enumerate(prices): hours[i] = number(v,-1000000,1000000)
    result["price_hourly"] = hours
    for key in ("price_min", "price_mean", "price_max"):
        result[key] = number(data.get(key),-1000000,1000000)
    result["price_partial"] = data.get("price_partial") is not False or any(v is None for v in hours)
    return result


def home_has_data(values):
    return any(values.get(key) is not None for key in HOME_FIELDS+DAY_FIELDS+("price_min","price_mean","price_max")) or any(v is not None for v in values["price_hourly"])


def read_home(fetch_json):
    """Use the compact endpoint first. Legacy battery read only if entirely unavailable."""
    try:
        current = home_values(fetch_json("/api/badger"))
        if home_has_data(current):
            return current
    except (OSError,ValueError,TypeError):
        pass
    battery = fetch_json("/api/battery")
    if not isinstance(battery,dict) or battery.get("simulated") is not False:
        raise ValueError("Invalid live battery payload")
    soc,watts = battery_values(battery)
    return home_values({"schema":1,"simulated":False,"battery_soc":soc,"battery_w":watts})



def stockholm_hour(timestamp):
    """Convert ESP32 Unix UTC to the local Swedish hour, including CET/CEST."""
    if number(timestamp,1577836800,4102444799) is None:
        return None
    try:
        # MicroPython may use 2000 rather than 1970 as its time epoch.
        offset = 946684800 if time.gmtime(0)[0]==2000 else 0
        _,month,day,hour,_,_,weekday,_ = time.gmtime(int(timestamp)-offset)[:8]
        # EU summer time runs from 01:00 UTC on the last Sunday in March
        # until 01:00 UTC on the last Sunday in October.
        after_change = day-(weekday+1)%7>=25 and (weekday!=6 or hour>=1)
        summer = 3<month<10 or (month==3 and after_change) or (month==10 and not after_change)
        return (hour+1+int(summer))%24
    except (ValueError,OverflowError,OSError):
        return None


FONT.update({"Ä": (10,0,14,17,31,17,17), "Ö": (10,0,14,17,17,17,14), "Å": (4,10,4,14,17,31,17), "/": (1,1,2,4,8,16,16), "*": (0,21,14,31,14,21,0)})


def home_layout(data=HOME_SAMPLE, status="ok"):
    """Four-way power flow and daily prices in native pixels; no power balance calculated here."""
    out = []
    def rect(x,y,w,h,shade=0):
        if w and h:
            out.append((x,y,w,h,shade))
    def line(x0,y0,x1,y1,shade=0):
        if y0 == y1:
            rect(min(x0,x1),y0,abs(x1-x0)+1,1,shade)
            return
        if x0 == x1:
            rect(x0,min(y0,y1),1,abs(y1-y0)+1,shade)
            return
        dx=abs(x1-x0); dy=-abs(y1-y0); sx=1 if x0 < x1 else -1; sy=1 if y0 < y1 else -1
        err=dx+dy
        while True:
            rect(x0,y0,1,1,shade)
            if x0==x1 and y0==y1: break
            e=2*err
            if e>=dy: err+=dy; x0+=sx
            if e<=dx: err+=dx; y0+=sy
    def outline(x,y,w,h,shade=0):
        rect(x,y,w,1,shade); rect(x,y+h-1,w,1,shade)
        rect(x,y,1,h,shade); rect(x+w-1,y,1,h,shade)
    def text(message,cx,y,scale=1,shade=0):
        x=cx-((len(message)*6-1)*scale)//2
        for char in message:
            for i,bits in enumerate(FONT[char]):
                j=0
                while j<5:
                    if not bits & (1<<(4-j)):
                        j+=1; continue
                    start=j
                    while j<5 and bits & (1<<(4-j)): j+=1
                    rect(x+start*scale,y+i*scale,(j-start)*scale,scale,shade)
            x+=6*scale
    def compact_text(message,cx,y,shade=0):
        # 1.5x bitmap: eleven pixel height, between the original 7 and 14.
        width=((len(message)*6-1)*3+1)//2
        x=cx-width//2
        for k,char in enumerate(message):
            for i,bits in enumerate(FONT[char]):
                y0=y+(i*3)//2; y1=y+((i+1)*3)//2
                for j in range(5):
                    if bits & (1<<(4-j)):
                        col=k*6+j
                        x0=x+(col*3)//2; x1=x+((col+1)*3)//2
                        rect(x0,y0,x1-x0,y1-y0,shade)
    def tiny_text(message,cx,y,shade=0):
        # Three-by-five pixel font reserved for axes and price statistics.
        tiny={"0":(7,5,5,5,7),"1":(2,6,2,2,7),"2":(7,1,7,4,7),"3":(7,1,7,1,7),"4":(5,5,7,1,1),"5":(7,4,7,1,7),"6":(7,4,7,5,7),"7":(7,1,2,2,2),"8":(7,5,7,5,7),"9":(7,5,7,1,7),"M":(5,7,7,5,5),"A":(2,5,7,5,5),"X":(5,5,2,5,5),"E":(7,4,6,4,7),"D":(6,5,5,5,6),"L":(4,4,4,4,7),"I":(7,2,2,2,7),"N":(5,7,7,7,5),"P":(6,5,6,4,4),"R":(6,5,6,5,5),"S":(7,4,7,1,7),"-":(0,0,7,0,0),".":(0,0,0,0,2)," ":(0,0,0,0,0),"/":(1,1,2,4,4),",":(0,0,0,2,4),"K":(5,5,6,5,5),"W":(5,5,7,7,5),"H":(5,5,7,5,5),"*":(0,5,2,5,0)}
        x=cx-(len(message)*4-1)//2
        for k,char in enumerate(message):
            for i,bits in enumerate(tiny[char]):
                for j in range(3):
                    if bits & (1<<(2-j)): rect(x+k*4+j,y+i,1,1,shade)
    def value(watts,cx,y,shade=0):
        if watts is None:
            label="-- W"
        elif abs(watts)<10000:
            label="%d W"%abs(round(watts))
        else:
            label=("%.1f KW"%(abs(watts)/1000)).replace(".",",")
        if len(label)<=6: text(label,cx,y,2,shade)
        elif len(label)<=8: compact_text(label,cx,y,shade)
        else: text(label,cx,y,1,shade)
    def total(keys,cx,y,shade=85):
        values=[data.get(k) for k in keys]
        partial=data.get("day_partial",[])
        # Energy accumulated during a day is Wh (or kWh), not W.
        # Keep a common unit for an in/out pair, even when one side is missing.
        use_kwh=any(v is not None and v>=10000 for v in values)
        def piece(value,key):
            if value is None: return "--"
            return (("%.1f"%(value/1000)).replace(".",",") if use_kwh else str(round(value)))+("*" if key in partial else "")
        message="/".join(piece(v,k) for v,k in zip(values,keys))+(" KWH" if use_kwh else " WH")
        if len(message)<=12: text(message,cx,y,1,shade)
        else: tiny_text(message,cx,y+1,shade)
    def arrow(x0,x1,y,direction):
        # Large filled heads for active flow; a dotted line for inactive links.
        if not direction:
            for x in range(x0,x1+1,4): rect(x,y,2 if x<x1 else 1,1,170)
            return
        tip=x1 if direction>0 else x0
        rect(x0,y-1,x1-x0+1,3)
        for i in range(8):
            rect(tip-direction*i,y-i,1,2*i+1)
    def icon(kind,cx,y,shade,soc=None):
        if kind=="solar":
            line(cx-13,y,cx+13,y,shade); line(cx-13,y,cx-16,y+11,shade); line(cx+13,y,cx+16,y+11,shade)
            line(cx-16,y+11,cx+16,y+11,shade); line(cx-14,y+5,cx+14,y+5,shade)
            line(cx-4,y,cx-5,y+11,shade); line(cx+4,y,cx+5,y+11,shade)
            line(cx,y+11,cx,y+14,shade); line(cx-7,y+14,cx+7,y+14,shade)
        elif kind=="grid":
            line(cx-3,y,cx-10,y+15,shade); line(cx+3,y,cx+10,y+15,shade)
            line(cx-3,y,cx+3,y,shade); line(cx-9,y+5,cx+9,y+5,shade)
            line(cx-13,y+9,cx+13,y+9,shade); line(cx-6,y+5,cx+7,y+12,shade)
            line(cx+6,y+5,cx-7,y+12,shade); line(cx-9,y+12,cx+9,y+12,shade)
        elif kind=="battery":
            x=cx-16
            outline(x,y+1,29,13,shade); rect(x+29,y+5,4,5,shade)
            if soc is not None: rect(x+2,y+3,int(25*soc/100),9,85 if shade==0 else 170)
        elif kind=="car":
            line(cx-15,y+6,cx-9,y,shade); line(cx-9,y,cx+8,y,shade); line(cx+8,y,cx+14,y+6,shade)
            rect(cx-17,y+6,35,7,shade); rect(cx-13,y+8,27,3,170 if shade==0 else 255)
            rect(cx-13,y+13,5,3,shade); rect(cx+9,y+13,5,3,shade)
    def house_icon(cx,y):
        line(cx-10,y+8,cx,y); line(cx,y,cx+10,y+8)
        line(cx-7,y+6,cx-7,y+15); line(cx+7,y+6,cx+7,y+15)
        line(cx-7,y+15,cx+7,y+15); outline(cx-2,y+9,5,7)
    def card(x,y,label,watts,kind,day_keys,soc=None):
        w=76; cx=x+w//2
        active=watts is not None and abs(watts)>=1
        edge=0 if active else 170
        ink=0 if active else 85
        header=0 if active else 170
        header_ink=255 if active else 0
        outline(x,y,w,82,edge)
        rect(x,y,w,13,header)
        if kind=="battery":
            show_soc="--%" if soc is None else "%d%%"%round(soc)
            text(label+" "+show_soc,cx,y+3,1,header_ink)
        else:
            text(label,cx,y+3,1,header_ink)
        icon(kind,cx,y+22,ink,soc)
        value(watts,cx,y+45,ink)
        rect(x+5,y+62,w-10,1,170)
        total(day_keys,cx,y+68,ink if active else 85)
    def price_chart():
        prices=data["price_hourly"]
        current_hour=stockholm_hour(data.get("timestamp")) if status=="ok" else None
        # Wider than the house, with a six-pixel margin to each side card.
        for (label,key),cx in zip((("MIN","price_min"),("MEDEL","price_mean"),("MAX","price_max")),(100,132,164)):
            tiny_text(label,cx,107,85)
            v=data[key]; digits="--" if v is None else str(round(v))
            if len(digits)>5: digits=str(round(v/1000))+"K"
            if len(digits)<=3: text(digits,cx,114)
            else: tiny_text(digits,cx,115)
        left=85; right=179; top=124; bottom=165
        # 24 hours mapped to three/four pixels per bar; no price calculation in Badger.
        known=[p for p in prices if p is not None]
        bounds=known+([data["price_mean"]] if data["price_mean"] is not None else [])
        lo=min([0]+bounds); hi=max([0]+bounds); span=max(hi-lo,1)
        def axis(v): return bottom-int(round((v-lo)*(bottom-top)/span))
        zero=axis(0)
        line(left,zero,right-1,zero,170)
        for i,price in enumerate(prices):
            x0=left+i*(right-left)//len(prices); x1=left+(i+1)*(right-left)//len(prices)-1
            if price is None:
                rect(x0,zero,max(1,x1-x0),1,170)
                continue
            py=axis(price)
            shade=0 if i==current_hour else 85
            rect(x0,min(zero,py),max(1,x1-x0),abs(zero-py),shade)
        if data["price_mean"] is not None:
            mean_y=axis(data["price_mean"])
            for x in range(left,right-1,4): rect(x,mean_y,2,1,0)
        if current_hour is not None:
            # Small black marker below the baseline remains visible for zero or missing prices.
            cx=left+(2*current_hour+1)*(right-left)//48
            rect(cx,166,1,1,0)
            rect(cx-1,167,3,2,0)
        if not known: tiny_text("PRIS SAKNAS",132,143,85)
        for label,cx in (("00",89),("06",109),("12",132),("18",155),("24",175)):
            tiny_text(label,cx,169)
    rect(0,0,264,176,255)
    card(3,3,"SOLPANELER",data['solar_w'],"solar",("solar_day_wh",))
    card(185,3,"ELNÄT",data['grid_w'],"grid",("grid_in_day_wh","grid_out_day_wh"))
    card(3,89,"BATTERI",data['battery_w'],"battery",("battery_in_day_wh","battery_out_day_wh"),data['battery_soc'])
    card(185,89,"BIL",data['car_w'],"car",("car_day_wh",))
    outline(97,14,70,89,85)
    text({"stale":"GAMLA DATA","data_error":"ESP32 FEL","wifi_error":"WIFI FEL","wifi_shutdown_error":"WIFI FEL","connecting":"ANSLUTER"}.get(status,"HUSET"),132,20)
    house_icon(132,32)
    house=data['house_w']
    text("--" if house is None else str(round(house)),132,56,2 if house is None or abs(house)<10000 else 1)
    text("W",132,73)
    rect(102,84,60,1,170)
    total(("house_day_wh",),132,91)
    def direction(value): return 0 if value is None or abs(value)<1 else 1 if value>0 else -1
    arrow(79,96,36,direction(data['solar_w']))
    arrow(167,184,36,-direction(data['grid_w']))
    arrow(79,96,95,-direction(data['battery_w']))
    arrow(167,184,95,direction(data['car_w']))
    price_chart()
    return out
