#!/usr/bin/env python3
"""Writes knowledge/guide.json: the "What does this mean?" guide.

The guide explains a reading, a check or a trouble code to someone who is not a mechanic: what it
measures, what is normal, what a high or low value points to, the likely causes in order, and what
to check first. It is written here as Python so it can carry comments; run this after editing:

    python3 knowledge/build_guide.py

and the result is copied to where it is served (see knowledge/README.md). All values are metric;
the pages convert them.

Every "normal" range is a typical figure for a healthy petrol car, not a limit from a maker's
manual. Where a figure depends on the engine, the text says so.
"""
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent

# ───────────────────────── readings ─────────────────────────
# normal: lo/hi in the reading's metric unit, "basis" says which figure of a drive to compare:
#   max (hottest, highest), min (lowest), avg, absmax (largest either way)
# "when": the condition the range assumes, in words.

S = {}

S["rpm"] = dict(
    what="How fast the engine is turning, in revolutions per minute.",
    normal=dict(lo=550, hi=950, basis="min", when="at idle with a warm engine", gate="warm",
                note="A cold engine idles faster for its first minutes; that is normal."),
    high=dict(means="Idle that stays high once the engine is warm usually means extra air is getting in, or the engine is being kept busy on purpose.",
              causes=["Vacuum or intake leak after the throttle", "Dirty or sticking throttle body", "Coolant temperature sensor reading cold",
                      "Air conditioning or a heavy electrical load raising idle on purpose"],
              check=["See whether the idle drops once the engine is fully warm and the A/C is off",
                     "Listen for a hiss around the intake with the engine running", "Look at idle fuel trim: a vacuum leak shows as positive trim"]),
    low=dict(means="Idle that sags or nearly stalls points to the engine struggling to keep going with little throttle.",
             causes=["Dirty throttle body", "Misfiring cylinder", "Weak fuel pressure", "Large vacuum leak confusing the air metering"],
             check=["Check for misfires and trouble codes", "Clean the throttle body", "Look at idle fuel trim"]),
)
S["speed"] = dict(what="Road speed as the engine computer sees it, from the wheel or gearbox sensors.",
                  extra="It can differ from the speedometer by a few percent; speedometers read slightly high on purpose.")
S["engine_load"] = dict(what="How hard the engine is working, as a share of what it could do at that speed. Idle sits around 15 to 30 percent; full throttle reaches 80 to 100.",
                        extra="Load is calculated, not measured, so it is mainly useful next to other readings.")
S["accel_pedal"] = dict(what="How far the accelerator pedal is pressed. Several checks use it to know when the driver is asking for power.")
S["throttle"] = dict(what="How far the throttle in the intake is open. On a modern car the engine computer opens it, not the pedal directly, so it does not always follow the pedal.")
S["timing_advance"] = dict(
    what="When the spark fires, in degrees of crankshaft rotation before the piston reaches the top. More advance means more power and efficiency, up to the point where the fuel starts to knock.",
    extra="It changes constantly with speed and load. A drop under load is the engine protecting itself from knock; see Knock control.")
S["coolant_temp"] = dict(
    what="Temperature of the engine's coolant: how warm the engine itself is.",
    normal=dict(lo=80, hi=108, basis="max", when="once the engine is warm", gate="warm",
                note="Many modern engines run as warm as 105 to 110 °C when cruising gently, to save fuel. The gauge on the dash is often damped and sits in the middle across that whole range."),
    high=dict(means="Coolant above about 113 °C means the cooling system is not keeping up. Sustained, it risks a warped head and a failed head gasket.",
              causes=["Low coolant, from a leak", "Failing water pump or thermostat", "Radiator fan not running", "Blocked or dirty radiator", "Air trapped in the system after a repair"],
              check=["Check the coolant level with the engine cold; never open a hot system", "Look under the car and around hoses for drips or white crust",
                     "With the engine warm and idling, check that the radiator fan comes on", "Stop driving hard until it is found"],
              urgency="Pull over and let it cool if the dash warns of overheating."),
    low=dict(means="An engine that never gets properly warm burns more fuel and wears faster.",
             causes=["Thermostat stuck open", "Coolant temperature sensor reading low", "Very short trips in cold weather"],
             check=["See how long it takes to warm up on a longer drive (the Warm-up check measures this)", "Feel whether the heater gets properly hot"]),
)
S["intake_air_temp"] = dict(
    what="Temperature of the air going into the engine. On a turbo car this is usually measured after the intercooler.",
    normal=dict(lo=-20, hi=60, basis="max", when="while driving",
                note="It sits 5 to 20 °C above the outside air when moving and climbs a lot in traffic or after hard acceleration."),
    high=dict(means="Hot intake air makes less power and makes the engine pull timing to avoid knock.",
              causes=["Heat soak in slow traffic or after parking", "An intercooler that is blocked, damaged or undersized", "Repeated hard acceleration", "Hot weather"],
              check=["Compare with the outside temperature: a gap above 30 °C while moving is high", "Look at the intercooler for debris or damage"]),
)
S["charge_air_temp"] = dict(S["intake_air_temp"], what="Temperature of the air after the turbocharger and intercooler, on its way into the engine.")
S["ambient_temp"] = dict(what="Outside air temperature, from the sensor behind the front bumper. It reads high when the car has been parked in the sun or is crawling in traffic.")
S["oil_temp"] = dict(
    what="Temperature of the engine oil.",
    normal=dict(lo=85, hi=125, basis="max", when="once the engine is warm", gate="warm",
                note="Oil warms up more slowly than coolant. Turbo engines often run oil at 100 to 115 °C on the motorway, and briefly hotter on a long climb."),
    high=dict(means="Oil much above 130 °C thins and ages fast, and protects the bearings and turbo less.",
              causes=["Towing, track use or long steep climbs", "Low oil level", "Oil cooler blocked or its thermostat stuck", "Cooling system already running hot"],
              check=["Check the oil level", "Look at coolant temperature at the same time", "Change the oil sooner if it has seen a lot of heat"]),
    low=dict(means="Oil that never gets above about 70 °C does not boil off the water and fuel it collects, which shortens its life.",
             causes=["Mostly short trips", "Cold weather"],
             check=["Take a longer drive now and then", "Shorten the oil change interval if most trips are short"]),
)
S["oil_pressure"] = dict(
    what="Pressure in the engine's oil system. Many modern engines vary it on purpose, low when cruising to save fuel and high under load.",
    normal=dict(lo=150, hi=600, basis="min", when="above 2500 rpm with warm oil",
                note="Low figures at idle or gentle cruising are normal on engines with a variable oil pump."),
    low=dict(means="Low oil pressure under load is serious: the bearings rely on it.",
             causes=["Low oil level", "Oil thinned by fuel or overdue for a change", "Failing oil pump or its control valve", "Worn bearings"],
             check=["Check the oil level now", "Stop driving if the car itself shows an oil pressure warning", "Have the pressure confirmed with a mechanical gauge"],
             urgency="If the oil warning light is on, stop the engine."),
)
S["map"] = dict(what="Absolute pressure in the intake manifold. At idle it is well below the outside air pressure (vacuum); on a turbo car under load it goes well above it (boost).")
S["baro"] = dict(what="Outside air pressure. About 101 kPa at sea level and falling with altitude; the engine uses it to adjust its fuelling and boost.",
                 normal=dict(lo=70, hi=106, basis="avg", when="any time"))
S["boost_actual"] = dict(what="Pressure the turbocharger is delivering into the intake, as an absolute figure (outside air pressure included). Compare it with the boost target.")
S["boost_target"] = dict(what="The boost pressure the engine computer is asking for at that moment. The difference between this and the actual boost is what the boost checks look at.")
S["boost"] = dict(
    what="How much the turbo is pressurising the intake above the outside air pressure.",
    normal=dict(lo=0, hi=200, basis="max", when="under full throttle",
                note="Stock small turbo engines make roughly 80 to 150 kPa at full throttle; tuned ones more."),
    low=dict(means="Boost that falls short of target means air is escaping or the turbo is not being driven hard enough.",
             causes=["Split or loose boost hose or intercooler pipe", "Failing diverter or blow-off valve", "Wastegate stuck open or its actuator failing", "Restricted air filter or intake", "Worn turbo"],
             check=["Look for oil-misted or loose joints on the intercooler pipes", "Have a boost leak test done (pressurising the intake)", "Check the diverter valve"]),
)
S["maf"] = dict(what="Mass of air entering the engine, from the air flow meter. Roughly 2 to 5 g/s at idle on a 2-litre engine and over 150 g/s at full power.",
                extra="A dirty meter under-reads, which shows up as positive fuel trims at higher loads.")
for b in ("1", "2"):
    S[f"stft_b{b}"] = dict(what=f"Short-term fuel trim, bank {b}: the quick correction the engine computer makes, second by second, to keep the mixture right. It swings around zero.",
                           extra="Watch the long-term trim and the total for anything meaningful.")
    S[f"ltft_b{b}"] = dict(what=f"Long-term fuel trim, bank {b}: the correction the engine computer has learned over time. Positive means it is adding fuel because the engine is running lean; negative means it is taking fuel away.")
    S[f"fuel_trim_b{b}"] = dict(
        what=f"Total fuel trim, bank {b}: short-term and long-term together. The best single figure for how far the engine is correcting its mixture.",
        normal=dict(lo=-8, hi=8, basis="avg", when="on a warm engine", gate="warm",
                    note="Within about ±8 % is healthy. Beyond ±10 % the engine is compensating for something; beyond ±20 % it runs out of room and sets a code."),
        high=dict(means="Positive trim means the engine is adding fuel because it measures more air or oxygen than it expects: it would run lean otherwise.",
                  causes=["Vacuum or intake leak (worst at idle, fading with load)", "Dirty air flow meter (worst at higher load)", "Weak fuel pump or clogged filter (worst under load)",
                          "Exhaust leak before the first oxygen sensor", "Leaking crankcase ventilation (PCV) valve"],
                  check=["Compare idle with load: high at idle only points to a vacuum leak; high under load only points to fuel delivery or the air meter",
                         "Listen for hissing around the intake and the PCV valve", "Look for codes P0171 or P0174"]),
        low=dict(means="Negative trim means the engine is taking fuel away because it is running rich.",
                 causes=["Leaking injector", "Purge valve stuck open (often after refuelling)", "Fuel pressure too high", "Oil diluted with fuel", "Oxygen sensor reading wrong"],
                 check=["See whether it is worse just after a fill-up (purge valve)", "Smell the oil dipstick for petrol", "Look for codes P0172 or P0175"]),
    )
S["lambda_cmd"] = dict(what="The air-fuel ratio the engine computer is asking for, as lambda. 1.00 is chemically correct; below 1 is rich (more fuel), used under full load to keep things cool.")
S["lambda"] = dict(what="The air-fuel ratio measured by the oxygen sensor before the catalytic converter, as lambda. It should follow the commanded lambda closely.",
                   normal=dict(lo=0.97, hi=1.03, basis="avg", when="cruising on a warm engine"))
S["rail_pressure"] = dict(
    what="Fuel pressure in the high-pressure rail feeding the injectors on a direct-injection engine.",
    normal=dict(lo=3000, hi=25000, basis="min", when="with the engine running",
                note="It ranges from about 30 to 60 bar at idle up to 150 to 250 bar under load, depending on the engine."),
    low=dict(means="Rail pressure that sags under load starves the injectors: power drops, and the engine may stutter or set a code.",
             causes=["Worn high-pressure fuel pump (or its cam follower, on some engines)", "Weak supply from the tank pump", "Faulty rail pressure sensor or regulator"],
             check=["Look at low-side fuel pressure at the same time: if that sags too, start with the tank pump", "Check for codes P0087 or P0191"]),
)
S["rail_pressure_target"] = dict(what="The rail pressure the engine computer is asking for. A gap between this and the actual rail pressure under load is what the fuel delivery check looks at.")
S["lp_fuel_pressure"] = dict(
    what="Pressure from the pump in the fuel tank, feeding the high-pressure pump on the engine.",
    normal=dict(lo=400, hi=700, basis="min", when="with the engine running",
                note="Typically about 4 to 6 bar. Some cars lower it on purpose at light load."),
    low=dict(means="If the supply from the tank sags, the high-pressure pump runs short and the engine loses power under load.",
             causes=["Tired in-tank fuel pump", "Clogged fuel filter", "Failing fuel pump control module", "Fuel demand beyond the pump (a tune or ethanol blends)"],
             check=["Watch it during a full-throttle pull: a drop of more than about 1 bar is a weak supply", "Check the fuel pump module's codes"]),
)
S["lp_fuel_pressure_target"] = dict(what="The low-side fuel pressure the engine computer is asking the tank pump for.")
S["fuel_level"] = dict(what="How full the tank is. It moves in steps and lags when the car is on a slope or turning.")
S["fuel_rate"] = dict(what="Fuel the engine is using right now, in litres per hour. It is close to zero when coasting in gear (fuel cut) and climbs steeply with load.")
S["ethanol"] = dict(what="Share of ethanol in the fuel, as measured by a flex-fuel sensor. Pump petrol in the US is usually up to 10 percent (E10).")
S["vbat"] = dict(
    what="Electrical system voltage at the diagnostic socket.",
    normal=dict(lo=13.4, hi=14.9, basis="avg", when="with the engine running",
                note="About 12.4 to 12.7 V with the engine off means a charged battery. Many modern cars let the voltage drop to around 12.5 V while cruising and charge harder when braking; that is normal smart charging."),
    high=dict(means="Voltage above about 15 V with the engine running overcharges the battery and can damage electronics.",
              causes=["Failing alternator voltage regulator", "Bad battery sensor (on cars that manage charging)"],
              check=["Have the charging system tested", "Look for a battery that is swollen or smells of sulphur"]),
    low=dict(means="Voltage that stays below about 13 V with the engine running means the battery is not being charged.",
             causes=["Failing alternator", "Slipping or worn drive belt", "Corroded or loose battery or ground cables", "Battery near the end of its life"],
             check=["Check the battery terminals for corrosion and tightness", "Have the battery and alternator load-tested (most parts stores do it free)"]),
)
S["ecu_voltage"] = dict(S["vbat"], what="Supply voltage as the engine computer measures it.")

S["battery_rest"] = dict(
    what="The battery's voltage just before the engine was started, after the car had stood for at least four hours. Standing lets the surface charge settle, so this shows how full the battery really is.",
    normal=dict(lo=12.4, hi=12.9, basis="min", when="after standing four hours or more",
                note="About 12.6 V is a full battery; 12.2 V is half full."),
    low=dict(means="A battery that rests low is not being fully recharged, or something drains it while parked. Left that way it ages fast and can fail to start the car on a cold morning.",
             causes=["Mostly short trips, so the alternator never refills it", "Something drawing current while the car is parked (a dash camera, a module that does not sleep)",
                     "A battery near the end of its life", "A charging fault"],
             check=["Take a longer drive, or put a charger on it overnight, and compare the next reading",
                    "Have the battery load-tested; most shops do it free", "If it keeps dropping, have a parasitic drain test done"]),
    high=dict(means="A resting voltage above about 13 V usually means the car had not really stood long, or a charger was just removed.",
              causes=["A charger connected recently", "The car was not left long enough to settle"],
              check=["Compare after a longer stand"]),
)

S["svc_oil_km"] = dict(
    what="How far the car thinks it can go before its next oil service, by its own count. BMWs adjust this from how the engine is driven, so hard or short-trip driving brings it closer.",
    low=dict(means="Below zero the oil service is overdue.", causes=["The service is due", "The counter was not reset at the last service"],
             check=["Book the oil service, or reset the counter if it was just done"]),
)

S["svc_plugs_km"] = dict(
    what="How far the car counts until the spark plugs are due, by its own count.",
    low=dict(means="Below zero the plugs are overdue. Worn plugs cause misfires, especially on a tuned engine.",
             causes=["The plugs are due", "The counter was not reset when they were changed"],
             check=["Have the plugs changed, or reset the counter if they were"]),
)

S["battery_crank"] = dict(
    what="The lowest voltage while the starter turned the engine. Starting is the hardest job a battery does, so a deep sag here is the clearest early sign of a weak battery.",
    normal=dict(lo=10.0, hi=12.5, basis="min", when="during an engine start",
                note="Measured at the diagnostic socket, a little below the battery itself. Cold weather lowers it."),
    low=dict(means="A battery that sags well below 10 V while starting has lost capacity. It may still start the car today, but it is the battery most likely to leave you stranded on the next cold morning.",
             causes=["Ageing battery (most last 4 to 6 years)", "Corroded or loose battery or ground cables", "A battery that is discharged (see resting voltage)",
                     "A starter motor drawing too much current"],
             check=["Have the battery load-tested", "Clean and tighten the battery terminals and ground straps",
                    "Look at the resting voltage: a full battery that still sags is worn out"]),
)
S["vbat_gateway"] = dict(S["vbat"], what="Battery voltage as the car's gateway module measures it.")
S["vbat_sensor"] = dict(S["vbat"], what="Battery voltage at the intelligent battery sensor on the battery's negative terminal.")
S["batt_current"] = dict(what="Current flowing into (positive) or out of (negative) the battery, from the battery sensor. Large discharge with the engine running means the alternator is not keeping up.")
S["batt_temp"] = dict(what="Battery temperature as the battery sensor estimates it. The car charges the battery to a lower voltage when it is hot.")
S["cat_temp"] = dict(
    what="Temperature of the catalytic converter, as the engine computer estimates or measures it.",
    normal=dict(lo=300, hi=850, basis="max", when="while driving", note="Usually 400 to 800 °C. Brief peaks above that under full load are normal."),
    high=dict(means="A converter running much above 900 °C is being fed unburnt fuel, which melts its core.",
              causes=["Misfires", "Running very rich", "Long periods at full load"],
              check=["Check for misfires and fix them before driving further", "Look at fuel trims"]),
)
S["mil"] = dict(what="Whether the check engine light is on (1) or off (0).")
S["dtc_count"] = dict(what="How many emission-related trouble codes the engine computer has stored.")
S["clr_dist"] = dict(what="Distance driven since trouble codes were last cleared. A small figure on a car you are looking to buy can mean someone cleared codes recently.")
S["warmups"] = dict(what="Engine warm-ups since codes were cleared. The car's self-tests need several before they report as ready.")
S["mil_dist"] = dict(what="Distance driven with the check engine light on.")
S["run_time"] = dict(what="Time since the engine was started.")
S["trip_time"] = dict(what="Time since this drive began, kept by CANary.")
S["odometer"] = dict(what="Total distance the car has covered. CANary reads the instrument cluster's own figure where the car allows, so it matches the dash.")
S["wastegate_duty"] = dict(what="How hard the engine computer is working the turbo's wastegate actuator to build boost. A duty that keeps climbing while boost stays short points to a leak or a tired turbo.")
S["engine_torque"] = dict(what="Torque the engine computer calculates the engine is making. Calculated, not measured.")
S["oil_level"] = dict(what="Oil level from the sensor in the sump, in millimetres. It only reads correctly with the engine off for a few minutes on level ground; while driving it moves around.")
for i in range(1, 7):
    S[f"knock_retard_c{i}"] = dict(ref="knock_retard_cyl")
    S[f"timing_c{i}"] = dict(ref="timing_cyl")
    S[f"misfire_c{i}"] = dict(ref="misfire_cyl")
    S[f"preign_c{i}"] = dict(ref="preign_cyl")
    S[f"rough_c{i}"] = dict(ref="rough_cyl")
S["knock_retard_cyl"] = dict(
    what="How much the engine computer has pulled the spark back on this cylinder because its knock sensor heard knock (fuel igniting too early).",
    normal=dict(lo=-3, hi=3, basis="absmax", when="under firm acceleration", note="Up to 2 to 3 degrees under hard acceleration is normal on most engines."),
    high=dict(means="Large or frequent corrections mean the engine is protecting itself and giving up power. One cylinder far worse than the rest points at that cylinder.",
              causes=["Low-octane or poor fuel", "Hot intake air", "Carbon build-up on the intake valves", "Worn spark plug or failing coil on that cylinder", "A tune asking for too much timing"],
              check=["Fill up with the octane the car (or tune) needs and compare", "If one cylinder stands out, swap its coil with a neighbour's and see whether the knock follows the coil"]),
)
S["knock_retard_worst"] = dict(S["knock_retard_cyl"], what="The largest knock correction of any cylinder at that moment.")
S["knock_retard_spread"] = dict(what="How much more the worst cylinder is being held back for knock than the best one. A large spread that keeps coming back points to one cylinder.")
S["timing_cyl"] = dict(what="Ignition timing on this cylinder, in degrees before top dead centre. On BMW engines this is the timing after knock corrections, so a cylinder that runs several degrees behind the others under load is the one being held back.",
                       extra="Look at the spread between cylinders rather than one value: all six move together with speed and load.")
S["timing_best"] = dict(what="Ignition timing of the most advanced cylinder at that moment.")
S["timing_worst"] = dict(what="Ignition timing of the most retarded cylinder at that moment: the one the engine is holding back the most.")
S["timing_spread"] = dict(
    what="How far the most retarded cylinder runs behind the most advanced one. On a healthy engine all cylinders fire within a couple of degrees of each other.",
    normal=dict(lo=0, hi=3, basis="avg", when="under firm acceleration", note="Short spikes during gear changes are normal."),
    high=dict(means="One cylinder held back much further than the others, drive after drive, is being protected from something on that cylinder.",
              causes=["Worn or cracked spark plug, or a failing coil, on that cylinder", "Leaking or partly blocked injector on that cylinder", "Carbon build-up", "Poor fuel"],
              check=["Find which cylinder it is in the drive's readings", "Swap that cylinder's coil with a neighbour's and see whether the problem follows it", "Replace plugs if they are due"]),
)
S["misfire_cyl"] = dict(
    what="How many misfires the engine computer has counted on this cylinder. A misfire is a cylinder that did not burn its charge.",
    normal=dict(lo=0, hi=2, basis="max", when="over a drive", note="A few on a cold start can be normal."),
    high=dict(means="Repeated misfires on one cylinder point at that cylinder's coil, plug or injector, and unburnt fuel overheats the catalytic converter.",
              causes=["Ignition coil", "Worn spark plug", "Leaking or blocked injector", "Low compression (worn valve or rings) on that cylinder"],
              check=["Swap the coil with a neighbouring cylinder's and see whether the misfire moves", "Replace plugs if due", "If neither moves it, have a compression test done"],
              urgency="A flashing check engine light means misfires bad enough to damage the converter: drive gently and have it seen soon."),
)
S["misfire_total"] = dict(S["misfire_cyl"], what="Misfires counted across all cylinders.",
                         normal=dict(lo=0, hi=8, basis="max", when="over a drive",
                                     note="Many engines count over the last few thousand turns, so a handful now and then is normal."))
S["preign_cyl"] = dict(
    what="How many pre-ignition events the engine computer has counted on this cylinder over the engine's life. Pre-ignition is the fuel and air lighting before the spark, usually at heavy throttle and low engine speed.",
    extra="The count only ever goes up. What matters is whether it rises, and how quickly: the Pre-ignition check counts each drive's rise.")
S["preignition_count"] = dict(S["preign_cyl"], what="Pre-ignition events counted across all cylinders over the engine's life.")
S["rough_cyl"] = dict(what="How unevenly this cylinder is running, from tiny changes in crankshaft speed as each cylinder fires. Close to zero is smooth.",
                      extra="A cylinder that drifts further from zero than the others is producing less power, often before misfires are counted.")
S["rough_spread"] = dict(what="Spread of the uneven-running figures across cylinders. A spread that grows over weeks often comes before misfires.")
S["cam_in_actual"] = dict(what="Where the intake camshaft actually is, in degrees. The engine moves it with oil pressure to suit speed and load.")
S["cam_in_target"] = dict(what="Where the engine computer wants the intake camshaft to be.")
S["cam_ex_actual"] = dict(what="Where the exhaust camshaft actually is, in degrees.")
S["cam_ex_target"] = dict(what="Where the engine computer wants the exhaust camshaft to be.")
S["cam_in_error"] = dict(what="How far the intake camshaft is from where it should be. Small and brief is normal; a lag that persists costs power and leads to a warning light.",
                         normal=dict(lo=0, hi=3, basis="avg", when="above 1500 rpm with a warm engine"))
S["cam_adapt_in"] = dict(what="The offset the engine computer has learned between where the intake cam should be and where it is at rest. On earlier VW and Audi EA888 engines a value beyond about −5° was the classic sign of a stretched timing chain; on Gen 3 engines that link is not established.")
S["cam_adapt_ex"] = dict(S["cam_adapt_in"], what="The learned offset for the exhaust camshaft. Read it together with the intake one.")
S["trans_temp"] = dict(
    what="Temperature of the automatic transmission's fluid.",
    normal=dict(lo=60, hi=105, basis="max", when="once warm", gate="warm", note="It usually settles between 80 and 100 °C."),
    high=dict(means="Fluid much above 115 °C ages quickly, and the gearbox protects itself with harsher or delayed shifts.",
              causes=["Towing, long climbs or stop-and-go in heat", "Old fluid", "Blocked or failing transmission cooler", "Slipping torque converter clutch"],
              check=["Note when it happens (towing, traffic, climbs)", "Ask when the fluid was last changed; many 'lifetime' fluids benefit from a change around 100,000 km"]),
)
S["trans_in_rpm"] = dict(what="How fast the gearbox's input shaft is turning. With the torque converter locked it matches engine speed.")
S["trans_out_rpm"] = dict(what="How fast the gearbox's output shaft is turning; proportional to road speed.")
S["gear"] = dict(what="The gear the automatic transmission is in.")
S["kickdown"] = dict(what="Whether the pedal is pressed past the kick-down point (1), asking the gearbox to drop gears for full power.")
S["tcc_slip"] = dict(
    what="Difference between engine speed and gearbox input speed. Zero means the torque converter's lock-up clutch has the engine and gearbox turning together.",
    normal=dict(lo=-40, hi=40, basis="avg", when="at a steady cruise in a high gear",
                note="When pulling away, at low speed and during shifts the converter slips by design, by hundreds of rpm."),
    high=dict(means="Slip that stays up or comes and goes at a steady cruise is what a shudder or a hesitation under light throttle looks like in the data.",
              causes=["Worn lock-up clutch in the torque converter", "Old or wrong fluid", "Transmission software needing an update", "Sticking lock-up control valve"],
              check=["Note the speed and gear when you feel it and compare with the drive's chart", "Ask a dealer whether there is a software update or a technical bulletin for the gearbox",
                     "Ask when the fluid was last changed"]),
)
S["tcc_slip_abs"] = dict(S["tcc_slip"], what="Torque converter slip, as a size regardless of direction.")
S["tcc_state"] = dict(what="Whether the torque converter's lock-up clutch is open, slipping in a controlled way, or fully locked, as the gearbox reports it.")
S["water_pump_rpm"] = dict(what="Speed of the electric water pump, on engines that have one. The engine computer runs it slowly when cold and faster when hot.")
S["fuel_temp"] = dict(what="Temperature of the fuel. Very hot fuel can vapour-lock a pump, which shows as stalling or a hard restart on a hot day.")
S["battery_soc"] = dict(
    what="How charged the 12 V battery is, by the battery monitor on its negative terminal, which counts the charge going in and out.",
    normal=dict(lo=60, hi=100, basis="min", when="at the start of a drive",
                note="Volkswagen's energy management keeps a healthy battery at about 70 to 85 %."),
    low=dict(means="Below about 60 % the car switches off start-stop, and lower still it sheds comfort features to save enough for the next start.",
             causes=["Short drives that do not put back what starting took", "Something drawing current while parked", "An ageing battery", "Charging system fault"],
             check=["Compare after a drive of half an hour or more", "Have the battery tested, and a parasitic drain test done if it keeps starting low"]))
S["battery_resistance"] = dict(
    what="The battery's internal resistance, as the battery monitor measures it during engine starts. It rises slowly as a battery ages.",
    extra="What matters is the trend: a battery whose resistance has climbed well above where it started struggles first on a cold morning.")
S["dash_oil_thermal_wear"] = dict(
    what="The instrument cluster's count of how much the oil has aged since the oil service was last reset: kilometres, weighted up for hot, hard use.",
    extra="It goes back to 0 when the oil service is reset on the dash. Glovebox watches for that and offers to log the oil change.")
for i in range(1, 5):
    S[f"misfire_life_c{i}"] = dict(ref="misfire_life_cyl")
S["misfire_life_cyl"] = dict(
    what="How many misfires the engine computer has counted on this cylinder since new.",
    extra="The count only goes up. Its rise per drive, which the Watched list shows for each cylinder, tells which cylinder misfires most, long before a misfire is bad enough to light the check engine light.")
S["oil_level"] = dict(
    what="The oil level, from the sensor in the sump, while the car is driven. It moves with acceleration, braking and corners; the oil level check takes the middle of many readings on a steady drive.",
    extra="Compare it with the engine's minimum: the gap between the two is what matters, not the figure on its own.")
S["oil_level_min"] = dict(what="The lowest oil level the engine computer accepts for the conditions. Below it, the dash asks for oil.")
S["fuel_pump_duty"] = dict(
    what="How hard the engine computer tells the in-tank fuel pump to run, as a share of its maximum.",
    normal=dict(lo=20, hi=85, basis="max", when="under load", note="On a stock EA888 it stays well clear of 100 % even at full throttle."),
    high=dict(means="A pump driven close to its maximum is either asked for more than it can give, or getting weak.",
              causes=["Ageing in-tank fuel pump", "Clogged fuel filter", "Low voltage at the pump", "Fuel demand raised by a tune"],
              check=["Note whether it happens at full throttle only", "Have the pump's delivery tested and the fuel filter checked"]))
S["oil_pressure"] = dict(
    what="Engine oil pressure, on engines whose computer reports it.",
    normal=dict(lo=150, hi=550, basis="avg", when="above 3000 rpm with warm oil", note="The EA888's oil pump switches between a low and a high pressure stage."),
    low=dict(means="Low oil pressure at speed starves the bearings, turbocharger and cam phasers.",
             causes=["Low oil level", "Worn oil pump or its control valve", "Wrong oil viscosity", "Worn engine bearings"],
             check=["Check the oil level now", "Have pressure confirmed with a mechanical gauge"], urgency="Stop driving if the car shows an oil pressure warning."))
S["fuel_in_oil"] = dict(
    what="The engine computer's estimate of how much fuel has washed into the oil. Direct injection adds a little on every cold start; a properly hot drive boils it off.",
    extra="A figure that stays up drive after drive means mostly short, cold drives, which thin the oil: take a longer drive now and then, or change the oil sooner.")

# ───────────────────────── checks: what to check first ─────────────────────────
# The causes are in the profiles next to each check; this adds the order to look in, and how soon.
C = {
    "coolant_overheat": dict(first=["Check the coolant level with the engine cold", "Look for leaks under the car and at hoses", "Confirm the radiator fan runs when the engine is hot"],
                             urgency="now"),
    "warmup_slow": dict(first=["Feel whether the heater gets properly hot on a longer drive", "Have the thermostat checked; it is a cheap part"], urgency="soon"),
    "fuel_trim_idle": dict(first=["Listen for a hiss around the intake with the engine idling", "Check the intake hoses and oil filler cap seal", "Have a smoke test done to find a vacuum leak"], urgency="soon"),
    "fuel_trim_load": dict(first=["Check when the fuel filter was last changed", "Clean or check the air flow meter", "Have fuel pressure measured under load"], urgency="soon"),
    "fuel_trim_bank_split": dict(first=["Look for a vacuum or exhaust leak on the bank that differs", "Check that bank's oxygen sensor"], urgency="soon"),
    "boost_under_target": dict(first=["Look for loose, split or oily boost pipes and intercooler joints", "Check the diverter (blow-off) valve", "Have a boost leak test done"], urgency="soon"),
    "boost_over_target": dict(first=["Check the wastegate actuator and its vacuum line or linkage", "On a tuned car, ask the tuner whether the boost target is right"], urgency="soon"),
    "charge_temp_rise": dict(first=["Look at the intercooler for leaves, dirt or damage", "Compare on a cooler day and in free-flowing traffic"], urgency="watch"),
    "charging_low": dict(first=["Check the battery terminals for corrosion and tightness", "Have the battery and alternator load-tested"], urgency="soon"),
    "charging_high": dict(first=["Have the charging system tested; a failing regulator can damage the battery and electronics"], urgency="soon"),
    "battery_rest_low": dict(first=["Take a longer drive or charge the battery overnight, then compare", "Have the battery load-tested", "If it keeps dropping, have a parasitic drain test done"], urgency="soon"),
    "battery_crank_low": dict(first=["Have the battery load-tested before the weather turns cold", "Clean and tighten the battery terminals and ground straps"], urgency="soon"),
    "oil_overheat": dict(first=["Check the oil level", "Look at coolant temperature on the same drive", "Change the oil early if it has seen sustained heat"], urgency="soon"),
    "catalyst_overheat": dict(first=["Check for misfires and fix them first", "Drive gently until it is found"], urgency="now"),
    "codes_cleared_recently": dict(first=["If you didn't clear them, ask whoever had the car why", "On a car you're buying, ask for the diagnostic history"], urgency="watch"),
    "knock_retard": dict(first=["Fill up with higher-octane fuel and compare after a tank", "Check when the spark plugs were last changed", "Look at intake air temperature on the same drive"], urgency="soon"),
    "knock_one_cylinder": dict(first=["Find the cylinder in the drive's readings", "Swap its coil with a neighbour's and see whether it follows", "Replace the plugs if they are due"], urgency="soon"),
    "timing_one_cylinder": dict(first=["Find the cylinder in the drive's readings", "Swap its coil with a neighbour's and see whether it follows", "Replace the plugs if they are due"], urgency="soon"),
    "misfires": dict(first=["Find which cylinder is counting misfires", "Swap its coil with a neighbour's and see whether the misfire moves", "Replace the plugs if they are due"], urgency="soon"),
    "preignition": dict(first=["Fill up with the highest-octane fuel sold nearby and see whether the count stops rising",
                               "Check the oil level and when the oil was last changed; use oil that meets the specification in the owner's manual",
                               "Avoid full throttle at low engine speed in a high gear: let the gearbox shift down first, especially loaded or climbing"],
                        urgency="soon"),
    "cam_adaptation_intake": dict(first=["Keep watching the trend week to week", "Ask a VW specialist whether the value matters on your engine generation before replacing anything"], urgency="watch"),
    "cam_adaptation_exhaust": dict(first=["Keep watching the trend week to week", "Read it together with the intake value"], urgency="watch"),
    "cam_tracking": dict(first=["Check the oil level and when it was last changed", "Have the cam control solenoids cleaned or checked"], urgency="soon"),
    "rail_pressure_low": dict(first=["Look at low-side fuel pressure on the same drive", "Have the high-pressure pump checked if the low side is fine"], urgency="soon"),
    "lp_fuel_low": dict(first=["Check when the fuel filter was last changed (if it has one outside the tank)", "Have the tank pump's delivery tested"], urgency="soon"),
    "oil_pressure_low": dict(first=["Check the oil level now", "Stop driving if the car shows an oil pressure warning", "Have pressure confirmed with a mechanical gauge"], urgency="now"),
    "oil_level_low": dict(first=["Check the dipstick on level ground with the engine off for a few minutes, and top up to the mark",
                                 "Note how much it took and when: Glovebox's notes are a good place",
                                 "If it keeps falling between oil changes, ask a VW specialist about oil consumption (piston rings, PCV valve)"],
                          urgency="soon"),
    "battery_charge_low": dict(first=["Take a drive of half an hour or more and see whether the next start is higher",
                                      "Have the battery tested; a battery over about five years old is often the answer",
                                      "If it keeps starting low after long drives, have a parasitic drain test done"],
                               urgency="soon"),
    "fuel_pump_effort": dict(first=["Check when the fuel filter was last changed, if the car has one outside the tank",
                                    "Look for codes about fuel pressure (P0087, P0191) or the fuel pump module",
                                    "Have the tank pump's delivery tested"],
                             urgency="watch"),
    "trans_temp_high": dict(first=["Note what you were doing (towing, traffic, climbs)", "Check when the transmission fluid was last changed"], urgency="soon"),
    "tcc_slip_cruise": dict(first=["Note the speed and gear when you feel a shudder or hesitation", "Ask a dealer about software updates and bulletins for the gearbox", "Ask when the fluid was last changed"], urgency="soon"),
}
URGENCY = {
    "now": "Deal with this before driving hard again.",
    "soon": "Have it looked at in the next few weeks.",
    "watch": "Nothing to do yet; keep an eye on the trend.",
}

# ───────────────────────── trouble codes ─────────────────────────
# Causes in order of how often they turn out to be the answer, then what to check first.
D = {
    "P0011": (["Old or low oil", "Sticking intake cam solenoid (VVT/VANOS)", "Worn timing chain or tensioner"], ["Check the oil level and its age", "Have the cam solenoid checked"]),
    "P0016": (["Stretched timing chain or worn guides", "Faulty cam or crank position sensor", "Cam solenoid problem"], ["Have the cam adaptation values read", "Listen for a rattle at cold start"]),
    "P0087": (["Weak high-pressure fuel pump", "Weak tank pump or blocked filter", "Faulty rail pressure sensor"], ["Look at low-side and rail pressure in a drive's readings", "Have the fuel pumps tested"]),
    "P0101": (["Dirty or failing air flow meter", "Air leak between the meter and the throttle", "Blocked air filter"], ["Check the air filter", "Clean the air flow meter with the proper cleaner", "Look for split intake hoses"]),
    "P0128": (["Thermostat stuck open", "Coolant temperature sensor reading low"], ["See how long the engine takes to warm up", "Replace the thermostat (common fix)"]),
    "P0171": (["Vacuum or intake leak", "Dirty air flow meter", "Weak fuel pump or blocked filter", "Leaking crankcase ventilation (PCV) valve"], ["Look at idle versus load fuel trims", "Have a smoke test done"]),
    "P0172": (["Leaking injector", "Purge valve stuck open", "Faulty oxygen sensor", "Fuel pressure too high"], ["See whether it appears after refuelling", "Smell the oil dipstick for petrol"]),
    "P0174": (["Vacuum or intake leak", "Dirty air flow meter", "Weak fuel delivery"], ["Same as P0171, on the other bank"]),
    "P0175": (["Leaking injector", "Purge valve stuck open", "Faulty oxygen sensor"], ["Same as P0172, on the other bank"]),
    "P0234": (["Wastegate stuck closed or its actuator failing", "Boost control valve fault", "Tune asking for more than the hardware delivers"], ["Have the wastegate and its control checked"]),
    "P0299": (["Boost leak (split pipe or loose clamp)", "Failing diverter valve", "Wastegate or its actuator", "Worn turbo"], ["Look for oily or loose intercooler joints", "Have a boost leak test done"]),
    "P0300": (["Several worn plugs or coils", "Vacuum leak", "Low fuel pressure", "Carbon build-up"], ["Find which cylinders the misfire counters point to", "Check plugs, coils and fuel trims"]),
    "P0301": (["Ignition coil on that cylinder", "Spark plug", "Injector", "Low compression"], ["Swap the coil with a neighbouring cylinder's and see whether the code moves"]),
    "P0324": (["Knock sensor or its wiring", "Real knock from poor fuel"], ["Check the knock sensor connector", "Fill up with the right octane"]),
    "P0325": (["Knock sensor or its wiring"], ["Check the connector and wiring at the knock sensor"]),
    "P0335": (["Crankshaft position sensor or its wiring"], ["Check the sensor connector; replace the sensor if the code returns"]),
    "P0340": (["Camshaft position sensor or its wiring", "Timing out of position"], ["Check the sensor connector and wiring"]),
    "P0400": (["Blocked EGR passages", "Faulty EGR valve"], ["Have the EGR valve and passages checked"]),
    "P0420": (["Catalytic converter worn out", "Rear oxygen sensor reading wrong", "Exhaust leak", "Engine running rich or misfiring (which kills converters)"], ["Fix any misfires or rich running first", "Check for exhaust leaks", "Then consider the converter"]),
    "P0430": (["Same as P0420, on the other bank"], ["Same as P0420"]),
    "P0441": (["Purge valve stuck", "Cracked evaporative hose"], ["Have the evaporative system smoke-tested"]),
    "P0442": (["Loose or worn fuel cap seal", "Small crack in an evaporative hose", "Leaking purge or vent valve"], ["Check the fuel cap seal and that it clicks shut", "Have the evaporative system smoke-tested"]),
    "P0455": (["Fuel cap left loose or missing", "Disconnected evaporative hose", "Vent valve stuck open"], ["Check the fuel cap first"]),
    "P0456": (["Fuel cap seal", "Tiny evaporative leak"], ["Replace the fuel cap (cheap) and see whether it returns"]),
    "P0496": (["Purge valve stuck open"], ["Replace the purge valve (common)"]),
    "P0505": (["Dirty throttle body", "Vacuum leak", "Idle control fault"], ["Clean the throttle body and relearn idle"]),
    "P0562": (["Weak battery", "Charging fault", "Corroded battery or ground cable"], ["Have the battery and alternator tested", "Clean the battery terminals"]),
    "P0563": (["Alternator overcharging (regulator)"], ["Have the charging system tested"]),
    "P0597": (["Thermostat heater circuit or the thermostat (cars with a map-controlled thermostat)"], ["Check the thermostat connector; the thermostat itself often needs replacing"]),
    "P0700": (["The transmission has stored its own code"], ["Read the transmission module's codes for the real fault"]),
    "P0715": (["Transmission input speed sensor or its wiring"], ["Read the transmission codes; check the sensor connector"]),
    "P0741": (["Worn torque converter lock-up clutch", "Old fluid", "Lock-up control solenoid"], ["Check the fluid's age and condition", "Ask about software updates for the gearbox"]),
}
for n in range(2, 7):
    D[f"P030{n}"] = D["P0301"]
D["P0332"] = D["P0325"]
URG_CODES = {"P0300": "now", "P0301": "soon", "P0087": "soon", "P0299": "soon", "P0234": "soon", "P0420": "watch", "P0430": "watch", "P0442": "watch", "P0455": "watch", "P0456": "watch",
             "P0562": "soon", "P0563": "soon", "P0016": "soon", "P0011": "soon", "P0741": "soon"}

UNIT_TOKENS = {"°C": ("°C", 1), "kPa": ("kPa", 1), "bar": ("kPa", 100), "km": ("km", 1), "km/h": ("km/h", 1)}
NUM = r"(-?[0-9][0-9,]*(?:\.[0-9]+)?)"


def tokens(text):
    """Writes figures with units as {value|unit} so the pages show them in the reader's units."""
    import re
    def one(n, u):
        unit, k = UNIT_TOKENS[u]
        v = float(n.replace(",", "")) * k
        return "{" + (str(int(v)) if v.is_integer() else f"{v:g}") + "|" + unit + "}"
    units = "|".join(re.escape(u) for u in sorted(UNIT_TOKENS, key=len, reverse=True))
    text = re.sub(NUM + r" (to|and|or) " + NUM + r" (" + units + r")\b(?!/)", lambda m: one(m.group(1), m.group(4)) + f" {m.group(2)} " + one(m.group(3), m.group(4)), text)
    text = re.sub(NUM + r" ?(" + units + r")(?![A-Za-z/])", lambda m: one(m.group(1), m.group(2)), text)
    return text


def tokenise(obj):
    if isinstance(obj, str):
        return tokens(obj)
    if isinstance(obj, list):
        return [tokenise(x) for x in obj]
    if isinstance(obj, dict):
        return {k: (tokenise(v) if k not in ("lo", "hi", "basis", "when", "gate", "ref") else v) for k, v in obj.items()}
    return obj


def main():
    signals = {}
    for k, v in S.items():
        signals[k] = tokenise(v)
    codes = {}
    for code, (causes, check) in D.items():
        codes[code] = {"causes": tokenise(causes), "check": tokenise(check)}
        u = URG_CODES.get(code) or URG_CODES.get(code[:4] + "1")
        if code.startswith("P030") and code != "P0300":
            u = "soon"
        if u:
            codes[code]["urgency"] = u
    guide = {
        "schema": 1,
        "about": "CANary's guide to what readings, checks and trouble codes mean. Written for people who are not mechanics. Ranges are typical figures for a healthy petrol car, not limits from a maker's manual. Generated by knowledge/build_guide.py.",
        "urgency": URGENCY,
        "signals": signals,
        "checks": tokenise(C),
        "codes": codes,
        "fallback": {
            "signal": "One of the many readings the car reports. CANary records it so it can be charted and compared, but no check uses it yet and the guide has nothing to add about it.",
            "code": "The car maker defines this code. A scan tool for the make, or a specialist, can tell you exactly what it covers.",
        },
    }
    text = json.dumps(guide, ensure_ascii=False, indent=1) + "\n"
    # The source of truth is knowledge/; the device serves copies from firmware/web/.
    targets = {HERE / "guide.json": text,
               HERE.parent / "firmware" / "web" / "guide.json": json.dumps(guide, ensure_ascii=False, separators=(",", ":")) + "\n",
               HERE.parent / "firmware" / "web" / "guide.js": (HERE / "guide.js").read_text(encoding="utf-8")}
    import sys
    if "--check" in sys.argv:
        stale = [str(p.relative_to(HERE.parent)) for p, t in targets.items() if not p.exists() or p.read_text(encoding="utf-8") != t]
        if stale:
            raise SystemExit("Out of date, run python3 knowledge/build_guide.py: " + ", ".join(stale))
        print("guide is up to date")
        return
    for p, t in targets.items():
        p.write_text(t, encoding="utf-8")
    print(f"knowledge/guide.json: {len(signals)} readings, {len(C)} checks, {len(codes)} codes (copied to firmware/web)")


if __name__ == "__main__":
    main()
