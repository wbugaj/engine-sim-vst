#ifndef ATG_ENGINE_SIM_UNITS_H
#define ATG_ENGINE_SIM_UNITS_H

#include "constants.h"

namespace units {
    // Force
    extern inline constexpr double N = 1.0;

    extern inline constexpr double lbf = N * 4.44822;

    // Mass
    extern inline constexpr double kg = 1.0;
    extern inline constexpr double g = kg / 1000.0;

    extern inline constexpr double lb = 0.45359237 * kg;

    // Distance
    extern inline constexpr double m = 1.0;
    extern inline constexpr double cm = m / 100.0;
    extern inline constexpr double mm = m / 1000.0;
    extern inline constexpr double km = m * 1000.0;

    extern inline constexpr double inch = cm * 2.54;
    extern inline constexpr double foot = inch * 12.0;
    extern inline constexpr double thou = inch / 1000.0;
    extern inline constexpr double mile = m * 1609.344;

    // Time
    extern inline constexpr double sec = 1.0;
    extern inline constexpr double minute = 60 * sec;
    extern inline constexpr double hour = 60 * minute;

    // Torque
    extern inline constexpr double Nm = N * m;
    extern inline constexpr double ft_lb = foot * lbf;

    // Power
    extern inline constexpr double W = Nm / sec;
    extern inline constexpr double kW = W * 1000.0;
    extern inline constexpr double hp = 745.699872 * W;

    // Volume
    extern inline constexpr double m3 = 1.0;
    extern inline constexpr double cc = cm * cm * cm;
    extern inline constexpr double mL = cc;
    extern inline constexpr double L = mL * 1000.0;
    extern inline constexpr double cubic_feet = foot * foot * foot;
    extern inline constexpr double cubic_inches = inch * inch * inch;
    extern inline constexpr double gal = 3.785411784 * L;

    // Molecular
    extern inline constexpr double mol = 1.0;
    extern inline constexpr double kmol = mol / 1000.0;
    extern inline constexpr double mmol = mol / 1000000.0;
    extern inline constexpr double lbmol = mol * 453.59237;

    // Flow-rate (moles)
    extern inline constexpr double mol_per_sec = mol / sec;
    extern inline constexpr double scfm = 0.002641 * lbmol / minute;

    // Area
    extern inline constexpr double m2 = 1.0;
    extern inline constexpr double cm2 = cm * cm;

    // Pressure
    extern inline constexpr double Pa = 1.0;
    extern inline constexpr double kPa = Pa * 1000.0;
    extern inline constexpr double MPa = Pa * 1000000.0;
    extern inline constexpr double atm = 101.325 * kPa;

    extern inline constexpr double mbar = Pa * 100.0;
    extern inline constexpr double bar = mbar * 1000.0;

    extern inline constexpr double psi = lbf / (inch * inch);
    extern inline constexpr double psig = psi;
    extern inline constexpr double inHg = Pa * 3386.3886666666713;
    extern inline constexpr double inH2O = inHg * 0.0734824;

    // Temperature
    extern inline constexpr double K = 1.0;
    extern inline constexpr double K0 = 273.15;
    extern inline constexpr double C = K;
    extern inline constexpr double F = (5.0 / 9.0) * K;
    extern inline constexpr double F0 = -459.67;

    // Energy
    extern inline constexpr double J = 1.0;
    extern inline constexpr double kJ = J * 1000;
    extern inline constexpr double MJ = J * 1000000;

    // Angles
    extern inline constexpr double rad = 1.0;
    extern inline constexpr double deg = rad * (constants::pi / 180);

    // Conversions
    inline constexpr double distance(double v, double unit) {
        return v * unit;
    }

    inline constexpr double area(double v, double unit) {
        return v * unit;
    }

    inline constexpr double torque(double v, double unit) {
        return v * unit;
    }

    inline constexpr double rpm(double rpm) {
        return rpm * 0.104719755;
    }

    inline constexpr double toRpm(double rad_s) {
        return rad_s / 0.104719755;
    }

    inline constexpr double pressure(double v, double unit) {
        return v * unit;
    }

    inline constexpr double psia(double p) {
        return units::pressure(p, units::psig) - units::pressure(1.0, units::atm);
    }

    inline constexpr double toPsia(double p) {
        return (p + units::pressure(1.0, units::atm)) / units::psig;
    }

    inline constexpr double mass(double v, double unit) {
        return v * unit;
    }

    inline constexpr double force(double v, double unit) {
        return v * unit;
    }

    inline constexpr double volume(double v, double unit) {
        return v * unit;
    }

    inline constexpr double flow(double v, double unit) {
        return v * unit;
    }

    inline constexpr double convert(double v, double unit0, double unit1) {
        return v * (unit0 / unit1);
    }

    inline constexpr double convert(double v, double unit) {
        return v / unit;
    }

    inline constexpr double celcius(double T_C) {
        return T_C * C + K0;
    }

    inline constexpr double kelvin(double T) {
        return T * K;
    }

    inline constexpr double fahrenheit(double T_F) {
        return F * (T_F - F0);
    }

    inline constexpr double toAbsoluteFahrenheit(double T) {
        return T / F;
    }

    inline constexpr double angle(double v, double unit) {
        return v * unit;
    }

    inline constexpr double energy(double v, double unit) {
        return v * unit;
    }

    // Physical Constants
    constexpr double AirMolecularMass = units::mass(28.97, units::g) / units::mol;
};

#endif /* ATG_ENGINE_SIM_UNITS_H */
