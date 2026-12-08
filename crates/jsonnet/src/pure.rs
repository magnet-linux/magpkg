//! Eager standard-library primitives operating on fully evaluated data.
use serde_json::{Number, Value};
use sha2::Digest as _;

type Result<T> = std::result::Result<T, String>;

fn finite(x: f64) -> Result<Value> {
    Number::from_f64(x)
        .map(Value::Number)
        .ok_or_else(|| "numeric result is not finite".into())
}

fn integer(value: &Value) -> Result<i64> {
    let n = value.as_f64().ok_or("expected a number")?;
    if n.abs() > 9_007_199_254_740_991.0 {
        return Err("value is outside the safe integer range".into());
    }
    Ok(n as i64)
}

pub(crate) fn apply(name: &str, args: &[Value]) -> Result<Value> {
    let arg = |i: usize| {
        args.get(i)
            .ok_or_else(|| format!("missing argument {} of std.{name}", i + 1))
    };
    let string = |i| {
        arg(i)?
            .as_str()
            .ok_or_else(|| format!("std.{name} expects a string"))
    };
    let number = |i| {
        arg(i)?
            .as_f64()
            .ok_or_else(|| format!("std.{name} expects a number"))
    };
    match name {
        "pow" => finite(number(0)?.powf(number(1)?)),
        "floor" => finite(number(0)?.floor()),
        "ceil" => finite(number(0)?.ceil()),
        "sqrt" => finite(number(0)?.sqrt()),
        "cos" => finite(number(0)?.cos()),
        "sin" => finite(number(0)?.sin()),
        "tan" => finite(number(0)?.tan()),
        "acos" => finite(number(0)?.acos()),
        "asin" => finite(number(0)?.asin()),
        "atan" => finite(number(0)?.atan()),
        "atan2" => finite(number(0)?.atan2(number(1)?)),
        "hypot" => finite(number(0)?.hypot(number(1)?)),
        "log" => finite(number(0)?.ln()),
        "exp" => finite(number(0)?.exp()),
        "exponent" => Ok(libm::frexp(number(0)?).1.into()),
        "mantissa" => finite(libm::frexp(number(0)?).0),
        "modulo" => {
            let divisor = number(1)?;
            if divisor == 0.0 {
                return Err("division by zero".into());
            }
            finite(number(0)? % divisor)
        }
        "md5" => Ok(format!("{:x}", md5::Md5::digest(string(0)?)).into()),
        "sha1" => Ok(format!("{:x}", sha1::Sha1::digest(string(0)?)).into()),
        "sha256" => Ok(format!("{:x}", sha2::Sha256::digest(string(0)?)).into()),
        "sha512" => Ok(format!("{:x}", sha2::Sha512::digest(string(0)?)).into()),
        "sha3" => Ok(format!("{:x}", sha3::Sha3_512::digest(string(0)?)).into()),
        "codepoint" => {
            let mut chars = string(0)?.chars();
            match (chars.next(), chars.next()) {
                (Some(c), None) => Ok((c as u32).into()),
                _ => Err("codepoint takes a string of length 1".into()),
            }
        }
        "char" => {
            let c = u32::try_from(integer(arg(0)?)?)
                .ok()
                .and_then(char::from_u32)
                .ok_or("invalid Unicode codepoint")?;
            Ok(c.to_string().into())
        }
        "encodeUTF8" => Ok(string(0)?.as_bytes().to_vec().into()),
        "decodeUTF8" => {
            let mut bytes = Vec::new();
            for item in arg(0)?.as_array().ok_or("decodeUTF8 expects an array")? {
                let n = item.as_f64().ok_or("expected a byte")?;
                if !(0.0..=255.0).contains(&n) || n.fract() != 0.0 {
                    return Err("expected a byte".into());
                }
                bytes.push(n as u8);
            }
            String::from_utf8(bytes)
                .map(Value::String)
                .map_err(|e| e.to_string())
        }
        "stripChars" | "lstripChars" | "rstripChars" => {
            let chars = string(1)?;
            let mut s = string(0)?;
            if name != "rstripChars" {
                s = s.trim_start_matches(|c| chars.contains(c));
            }
            if name != "lstripChars" {
                s = s.trim_end_matches(|c| chars.contains(c));
            }
            Ok(s.into())
        }
        "substr" => {
            let start =
                usize::try_from(integer(arg(1)?)?).map_err(|_| "negative substring start")?;
            let length =
                usize::try_from(integer(arg(2)?)?).map_err(|_| "negative substring length")?;
            Ok(string(0)?
                .chars()
                .skip(start)
                .take(length)
                .collect::<String>()
                .into())
        }
        "strReplace" | "splitLimit" => {
            let s = string(0)?;
            let from = string(1)?;
            if from.is_empty() {
                return Err("empty search string".into());
            }
            if name == "strReplace" {
                return Ok(s.replace(from, string(2)?).into());
            }
            let max = integer(arg(2)?)?;
            let count = if max < 0 {
                usize::MAX
            } else {
                (max as usize).saturating_add(1)
            };
            Ok(Value::Array(
                s.splitn(count, from).map(Value::from).collect(),
            ))
        }
        "asciiLower" => Ok(string(0)?.to_ascii_lowercase().into()),
        "asciiUpper" => Ok(string(0)?.to_ascii_uppercase().into()),
        "range" => {
            let first = integer(arg(0)?)?;
            let last = integer(arg(1)?)?;
            let mut values = Vec::new();
            let count =
                usize::try_from((last - first + 1).max(0)).map_err(|_| "range too large")?;
            values
                .try_reserve_exact(count)
                .map_err(|_| "range too large")?;
            values.extend((first..=last).map(Value::from));
            Ok(Value::Array(values))
        }
        "parseJson" => {
            serde_json::from_str(string(0)?).map_err(|e| format!("JSON parse error: {e}"))
        }
        _ => Err(format!("unknown builtin std.{name}")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    #[test]
    fn utf8_and_numeric_edges() {
        assert_eq!(
            apply("substr", &[json!("Å🙂b"), json!(1), json!(1)]).unwrap(),
            json!("🙂")
        );
        assert!(apply("decodeUTF8", &[json!([255])]).is_err());
        assert!(apply("codepoint", &[json!("ab")]).is_err());
        assert_eq!(
            apply("exponent", &[json!(f64::from_bits(1))]).unwrap(),
            json!(-1073)
        );
        assert!(apply("log", &[json!(-1)]).is_err());
    }
}
