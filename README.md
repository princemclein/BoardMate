# BoardMate

BoardMate is a C console app for boarding house owners. Register rooms and tenant stays, split monthly electricity and water bills, record payments, and print text receipts.

## Build and run

Use GCC and PowerShell on Windows. From the project folder, run

```powershell
gcc -std=c11 -Wall -Wextra boardMate.c -o boardMate.exe
.\boardMate.exe
```

BoardMate reads and writes records in the **current working directory**. A fresh installation starts empty. Returning users can keep their existing `rooms.txt` and `tenants.txt`. Back up these files before updating an older checkout that tracked them in Git.

## Monthly workflow

1. **Add rooms (2)**. Give the starting room number, capacity and electricity submeter status. Use separate batches for nonconsecutive rooms.
2. **Add tenant (3)**. Enter the room, name and move-in date. Dates use `YYYY-MM-DD` from 2000 onward. Enter `0` for an open stay. Capacity is checked across the entire stay, including future bookings.
3. **Set move-out (4)** and **Occupancy (1)**. Check all stays before billing. Both move-in and move-out days count. Occupancy shows status on the selected date and days for the whole calendar month.
4. **Create or view bill (5)**. Choose `YYYY-MM`. Enter guest-nights per host, electricity usage and rates, fixed charge, eligible brownout credit, water usage and water cost. Enter each occupied metered room's monthly kWh consumption. Review the totals and tenant shares. Choose `0` to discard the preview or `1` to post.
5. **Account (6)** lists a tenant's monthly charges, payments and outstanding balance. **Payment (7)** accepts a dated partial or full payment for one month, up to the amount due. Confirm the date and amount before saving.
6. **Receipt (8)** writes `receipt-YYYY-MM-ID.txt`. Recording a payment also refreshes this file. Each receipt shows the usage split, charges, payment history and balance.
7. **Forecast (9)** estimates the month after the latest posted bill using the average consumption and costs of up to three most recent posted months. Missing months are skipped. The estimate assumes similar occupancy and rates.

Choose **0** at the main menu to exit. Confirmed changes are saved immediately. **Posting is final.** Reopening a posted month displays its saved bill. BoardMate rejects stay changes that would alter billed days. There is no in-app reversal of posted bills or payments.

## How charges are split

- Each occupied day counts as one person-day. Each overnight guest adds one weighted day to the host. Two guests staying three nights add six weighted days.
- Water and the fixed electricity charge use each tenant's fraction of total weighted days.
- Electricity uses a flat rate or two tiers. Enter `0` for the first-tier limit to use a flat rate. Otherwise the second rate applies only to kWh above the limit. Enter rates with up to four decimal places, consumption and money with up to two.
- Enter the eligible brownout credit as a monetary amount, up to the energy charge. BoardMate subtracts it before allocating energy costs. The operator determines eligibility and the credit amount.
- Each submeter's kWh is split among that room's tenants by weighted days. In a mixed house, enter the common-area kWh from the remainder. All tenants share common usage, and unmetered rooms split the rest. If all occupied rooms are metered, all remaining kWh is common. Without submeters, all usage is shared by weighted days.
- Each tenant pays their fraction of house kWh times the net energy charge. BoardMate rounds cumulative shares to cents so tenant charges add up to the bill. Use one currency throughout.

For example, a house uses 100 kWh with 60 kWh in a metered room, 10 kWh in common areas and 30 kWh in unmetered rooms. A tenant with 16 of 30 weighted days in the metered room and 16 of 60 in the house gets `60 x 16/30 + 10 x 16/60 = 34.667 kWh` rounded for display. At 5 per kWh for the first 50 and 7 thereafter, less a 60 credit, the house owes 540 for energy. The tenant owes 187.20 before the fixed charge and water.

## Local records and tests

Use one running copy per data folder. Keep `rooms.txt`, `tenants.txt` and `ledger.txt` together and back them up as a set. These files and receipts contain plain-text personal and billing information. Git ignores them and compiled executables. If a saved record fails validation, check the files or restore a consistent backup before continuing.

Run the end-to-end check in PowerShell. It builds with warnings treated as errors, uses disposable records in a temporary folder and removes them afterward.

```powershell
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File .\test.ps1
```
